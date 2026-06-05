/*
 * so2_location.c — Módulo de kernel para sincronização espacial
 * INE5424 - Sistemas Operacionais II / 2026-1 — Grupo A6
 *
 * DESIGN:
 *   Este módulo substitui o daemon userspace (location_manager.cpp) que
 *   lia /proc/uptime. Aqui a simulação de posição roda DENTRO do kernel,
 *   usando APIs reais: get_jiffies_64(), timer_list, proc_create/seq_file.
 *
 *   Interface exposta: /proc/so2_location
 *   Formato: x=<N> y=<N> jiffies=<N> cycle=<N> vm_id=<N>
 *
 * Uso:
 *   insmod so2_location.ko vm_id=<N>   (N entre 1 e 16)
 *   cat /proc/so2_location
 *   rmmod so2_location
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/spinlock.h>
#include <linux/moduleparam.h>
#include <linux/types.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Grupo A6 - INE5424");
MODULE_DESCRIPTION("Módulo de localização espacial para veículos autônomos SO2");
MODULE_VERSION("1.0");

/* ── Parâmetro de módulo ─────────────────────────────────────────────── */

static int vm_id = 1;
module_param(vm_id, int, 0444);
MODULE_PARM_DESC(vm_id, "ID da VM (1..16, padrão: 1)");

/* ── Constantes ──────────────────────────────────────────────────────── */

/* Timer dispara 2 vezes por segundo para simular movimento */
#define TIMER_INTERVAL_JIFFIES  (HZ / 2)

/* Deslocamento máximo por ciclo em metros */
#define MAX_DELTA  10

/* ── Estado interno (protegido por spinlock) ─────────────────────────── */

static DEFINE_SPINLOCK(loc_lock);

static s32 g_x    = 0;
static s32 g_y    = 0;
static u64 g_jiffies_last = 0;
static u64 g_cycle = 0;

static struct timer_list  g_timer;
static struct proc_dir_entry *g_proc_entry;

/* ── Posições iniciais determinísticas por vm_id ─────────────────────── */
/*
 * Cada VM começa em quadrante diferente, dispersas num grid de ~1km.
 * Tabela indexada por (vm_id - 1), mod 16.
 * Sem rand()/srand() — proibido no kernel.
 */
/*
 * Posições iniciais para 24 VMs: 4 RSUs + 5 veículos por quadrante
 *
 * Layout (vm_id 1-based, índice = vm_id - 1):
 *   VM 1        = RSU Q11 ( x>0, y>0 )   pos: ( 500,  500)
 *   VM 2        = RSU Q01 ( x<0, y>0 )   pos: (-500,  500)
 *   VM 3        = RSU Q10 ( x>0, y<0 )   pos: ( 500, -500)
 *   VM 4        = RSU Q00 ( x<0, y<0 )   pos: (-500, -500)
 *   VMs  5- 9   = Veículos Q11
 *   VMs 10-14   = Veículos Q01
 *   VMs 15-19   = Veículos Q10
 *   VMs 20-24   = Veículos Q00
 */
static const s32 INIT_X[24] = {
      500,  -500,   500,  -500,   /* VMs  1- 4: RSUs                */
      100,   200,   400,   300,   /* VMs  5- 8: Veículos Q11 (x>0)  */
      150,  -100,  -200,  -400,   /* VMs  9-12: Veiculo Q11 + Q01   */
     -300,  -150,   100,   200,   /* VMs 13-16: Veículos Q01 + Q10  */
      400,   300,   150,  -100,   /* VMs 17-20: Veículos Q10 + Q00  */
     -200,  -400,  -300,  -150,   /* VMs 21-24: Veículos Q00 (x<0)  */
};
static const s32 INIT_Y[24] = {
      500,   500,  -500,  -500,   /* VMs  1- 4: RSUs                */
      100,   300,   150,   400,   /* VMs  5- 8: Veículos Q11 (y>0)  */
      250,   100,   300,   150,   /* VMs  9-12: Veiculo Q11 + Q01   */
      400,   250,  -100,  -300,   /* VMs 13-16: Veículos Q01 + Q10  */
     -150,  -400,  -250,  -100,   /* VMs 17-20: Veículos Q10 + Q00  */
     -300,  -150,  -400,  -250,   /* VMs 21-24: Veículos Q00 (y<0)  */
};

/* ── Cálculo de dx/dy ────────────────────────────────────────────────── */
/*
 * Mesma lógica do location_manager.cpp userspace para consistência.
 * Mistura get_jiffies_64() com vm_id via XOR + shift + multiplicação,
 * gerando deltas não-lineares e distintos por VM no mesmo instante.
 */
static void compute_delta(u64 now_j, s32 *dx, s32 *dy)
{
    u32 hx = (u32)(  (now_j * (u64)(vm_id * 3 + 1))
                   ^ (now_j >> 3)
                   ^ (u64)(vm_id * 0x9e3779b9U));

    u32 hy = (u32)(  (now_j * (u64)(vm_id * 7 + 5))
                   ^ (now_j << 2)
                   ^ (u64)(vm_id * 0x6c62272eU));

    /* Range [-MAX_DELTA, +MAX_DELTA] metros por ciclo */
    *dx = (s32)(hx % (2 * MAX_DELTA + 1)) - MAX_DELTA;
    *dy = (s32)(hy % (2 * MAX_DELTA + 1)) - MAX_DELTA;
}

/* ── Callback do timer ───────────────────────────────────────────────── */

static void location_timer_cb(struct timer_list *t)
{
    u64 now = get_jiffies_64();
    s32 dx, dy;

    compute_delta(now, &dx, &dy);

    spin_lock(&loc_lock);
    g_x += dx;
    g_y += dy;
    g_jiffies_last = now;
    g_cycle++;
    spin_unlock(&loc_lock);

    mod_timer(&g_timer, jiffies + TIMER_INTERVAL_JIFFIES);
}

/* ── Interface /proc ─────────────────────────────────────────────────── */

static int location_show(struct seq_file *m, void *v)
{
    s32 x, y;
    u64 jf, cycle;

    spin_lock(&loc_lock);
    x     = g_x;
    y     = g_y;
    jf    = g_jiffies_last;
    cycle = g_cycle;
    spin_unlock(&loc_lock);

    seq_printf(m, "x=%d y=%d jiffies=%llu cycle=%llu vm_id=%d\n",
               x, y,
               (unsigned long long)jf,
               (unsigned long long)cycle,
               vm_id);
    return 0;
}

static int location_open(struct inode *inode, struct file *file)
{
    return single_open(file, location_show, NULL);
}

static const struct proc_ops location_proc_ops = {
    .proc_open    = location_open,
    .proc_read    = seq_read,
    .proc_lseek   = seq_lseek,
    .proc_release = single_release,
};

/* ── init ────────────────────────────────────────────────────────────── */

static int __init so2_location_init(void)
{
    int idx;

    if (vm_id < 1 || vm_id > 24) {
        pr_err("so2_location: vm_id inválido (%d). Use 1..24.\n", vm_id);
        return -EINVAL;
    }

    idx  = (vm_id - 1) % 24;
    g_x  = INIT_X[idx];
    g_y  = INIT_Y[idx];
    g_jiffies_last = get_jiffies_64();

    g_proc_entry = proc_create("so2_location", 0444, NULL, &location_proc_ops);
    if (!g_proc_entry) {
        pr_err("so2_location: falha ao criar /proc/so2_location\n");
        return -ENOMEM;
    }

    timer_setup(&g_timer, location_timer_cb, 0);
    mod_timer(&g_timer, jiffies + TIMER_INTERVAL_JIFFIES);

    pr_info("so2_location: VM%d carregado — pos inicial x=%d y=%d jiffies=%llu\n",
            vm_id, g_x, g_y, (unsigned long long)g_jiffies_last);
    return 0;
}

/* ── exit ────────────────────────────────────────────────────────────── */

static void __exit so2_location_exit(void)
{
    timer_delete_sync(&g_timer);
    proc_remove(g_proc_entry);
    pr_info("so2_location: VM%d descarregado — último ciclo x=%d y=%d\n",
            vm_id, g_x, g_y);
}

module_init(so2_location_init);
module_exit(so2_location_exit);