/*
 * so2_location.c — Módulo de kernel para sincronização espacial
 * INE5424 - Sistemas Operacionais II / 2026-1 — Grupo A6
 *
 * Layout de 24 VMs: 4 RSUs + 5 veículos por quadrante
 *   VM  1       = RSU Q11  (x>0, y>0)  pos fixa: ( 500,  500)
 *   VM  2       = RSU Q01  (x<0, y>0)  pos fixa: (-500,  500)
 *   VM  3       = RSU Q10  (x>0, y<0)  pos fixa: ( 500, -500)
 *   VM  4       = RSU Q00  (x<0, y<0)  pos fixa: (-500, -500)
 *   VMs  5- 9   = Veículos Q11
 *   VMs 10-14   = Veículos Q01
 *   VMs 15-19   = Veículos Q10
 *   VMs 20-24   = Veículos Q00
 *
 * Interface: /proc/so2_location
 * Formato:   x=<N> y=<N> jiffies=<N> cycle=<N> vm_id=<N> role=<RSU|VEICULO> quad=<Q11|Q01|Q10|Q00>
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
#include <linux/random.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Grupo A6 - INE5424");
MODULE_DESCRIPTION("Módulo de localização espacial — 4 RSUs + 20 Veículos");
MODULE_VERSION("2.0");

/* ── Parâmetro de módulo ─────────────────────────────────────────────── */
static int vm_id = 1;
module_param(vm_id, int, 0444);
MODULE_PARM_DESC(vm_id, "ID da VM (1..24). VMs 1-4 = RSU, 5-24 = Veículo.");

/* ── Constantes ──────────────────────────────────────────────────────── */
#define TIMER_INTERVAL_JIFFIES  (HZ / 2)   /* 2x por segundo */
#define MAX_DELTA               10          /* metros por ciclo */
#define NUM_VMS                 24
#define NUM_RSUS                4

/* ── Estado interno ──────────────────────────────────────────────────── */
static DEFINE_SPINLOCK(loc_lock);
static s32 g_x     = 0;
static s32 g_y     = 0;
static u64 g_jiffies_last = 0;
static u64 g_cycle = 0;
static int g_is_rsu = 0;   /* RSUs não se movem */

static struct timer_list      g_timer;
static struct proc_dir_entry *g_proc_entry;

/* ── Posições iniciais (vm_id 1-based, índice = vm_id - 1) ───────────── */
/*
 * RSUs (VMs 1-4): posição FIXA no centro do quadrante — não se movem.
 * Veículos (VMs 5-24): posição inicial dentro do quadrante correto.
 *
 *   Q11: x>0, y>0   Q01: x<0, y>0   Q10: x>0, y<0   Q00: x<0, y<0
 */
static const s32 INIT_X[NUM_VMS] = {
/*VM01*/  500, /*VM02*/ -500, /*VM03*/  500, /*VM04*/ -500,  /* RSUs        */
/*VM05*/  100, /*VM06*/  200, /*VM07*/  400, /*VM08*/  300,  /* Veic. Q11   */
/*VM09*/  150, /*VM10*/ -100, /*VM11*/ -200, /*VM12*/ -400,  /* Q11 + Q01   */
/*VM13*/ -300, /*VM14*/ -150, /*VM15*/  100, /*VM16*/  200,  /* Q01 + Q10   */
/*VM17*/  400, /*VM18*/  300, /*VM19*/  150, /*VM20*/ -100,  /* Q10 + Q00   */
/*VM21*/ -200, /*VM22*/ -400, /*VM23*/ -300, /*VM24*/ -150,  /* Veic. Q00   */
};
static const s32 INIT_Y[NUM_VMS] = {
/*VM01*/  500, /*VM02*/  500, /*VM03*/ -500, /*VM04*/ -500,  /* RSUs        */
/*VM05*/  100, /*VM06*/  300, /*VM07*/  150, /*VM08*/  400,  /* Veic. Q11   */
/*VM09*/  250, /*VM10*/  100, /*VM11*/  300, /*VM12*/  150,  /* Q11 + Q01   */
/*VM13*/  400, /*VM14*/  250, /*VM15*/ -100, /*VM16*/ -300,  /* Q01 + Q10   */
/*VM17*/ -150, /*VM18*/ -400, /*VM19*/ -250, /*VM20*/ -100,  /* Q10 + Q00   */
/*VM21*/ -300, /*VM22*/ -150, /*VM23*/ -400, /*VM24*/ -250,  /* Veic. Q00   */
};

/* Quadrante por vm_id (1-based) */
static const char *QUAD_NAME[NUM_VMS] = {
    "Q11","Q01","Q10","Q00",  /* RSUs  1-4  */
    "Q11","Q11","Q11","Q11","Q11",  /* Veic 5-9   */
    "Q01","Q01","Q01","Q01","Q01",  /* Veic 10-14 */
    "Q10","Q10","Q10","Q10","Q10",  /* Veic 15-19 */
    "Q00","Q00","Q00","Q00","Q00",  /* Veic 20-24 */
};

/* ── Cálculo de dx/dy (apenas para veículos) ─────────────────────────── */
static void compute_delta(s32 *dx, s32 *dy)
{
    /* Aleatório verdadeiro via CSPRNG do kernel — range [-10, +10] para cada eixo */
    *dx = (s32)(get_random_u32() % (2 * MAX_DELTA + 1)) - MAX_DELTA;
    *dy = (s32)(get_random_u32() % (2 * MAX_DELTA + 1)) - MAX_DELTA;
}

/* ── Callback do timer ───────────────────────────────────────────────── */
static void location_timer_cb(struct timer_list *t)
{
    u64 now = get_jiffies_64();

    spin_lock(&loc_lock);
    if (!g_is_rsu) {
        /* Veículos se movem; RSUs ficam paradas */
        s32 dx, dy;
        compute_delta(&dx, &dy);
        g_x += dx;
        g_y += dy;
    }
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

    seq_printf(m,
        "x=%d y=%d jiffies=%llu cycle=%llu vm_id=%d role=%s quad=%s\n",
        x, y,
        (unsigned long long)jf,
        (unsigned long long)cycle,
        vm_id,
        g_is_rsu ? "RSU" : "VEICULO",
        QUAD_NAME[vm_id - 1]);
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

    if (vm_id < 1 || vm_id > NUM_VMS) {
        pr_err("so2_location: vm_id inválido (%d). Use 1..%d.\n",
               vm_id, NUM_VMS);
        return -EINVAL;
    }

    idx       = vm_id - 1;
    g_x       = INIT_X[idx];
    g_y       = INIT_Y[idx];
    g_is_rsu  = (vm_id <= NUM_RSUS) ? 1 : 0;
    g_jiffies_last = get_jiffies_64();

    g_proc_entry = proc_create("so2_location", 0444, NULL, &location_proc_ops);
    if (!g_proc_entry) {
        pr_err("so2_location: falha ao criar /proc/so2_location\n");
        return -ENOMEM;
    }

    timer_setup(&g_timer, location_timer_cb, 0);
    mod_timer(&g_timer, jiffies + TIMER_INTERVAL_JIFFIES);

    pr_info("so2_location: VM%d [%s/%s] carregado — pos=(%d,%d) jiffies=%llu\n",
            vm_id, g_is_rsu ? "RSU" : "VEICULO", QUAD_NAME[idx],
            g_x, g_y, (unsigned long long)g_jiffies_last);
    return 0;
}

/* ── exit ────────────────────────────────────────────────────────────── */
static void __exit so2_location_exit(void)
{
    timer_delete_sync(&g_timer);
    proc_remove(g_proc_entry);
    pr_info("so2_location: VM%d [%s] descarregado — pos=(%d,%d)\n",
            vm_id, g_is_rsu ? "RSU" : "VEICULO", g_x, g_y);
}

module_init(so2_location_init);
module_exit(so2_location_exit);