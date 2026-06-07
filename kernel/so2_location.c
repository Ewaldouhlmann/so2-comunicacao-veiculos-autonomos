/*
 * so2_location.c — Módulo de kernel para sincronização espacial
 * INE5424 SO2 / 2026-1 — Grupo A6
 *
 * Interface: /proc/so2_location   →   x=<N> y=<N>
 * VMs 1-4  = RSU  (posição fixa nos cantos ±500)
 * VMs 5-24 = Veículo (delta random [-10,+10] a cada HZ/2)
 * Uso: insmod so2_location.ko vm_id=<N>
 */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/timer.h>
#include <linux/spinlock.h>
#include <linux/moduleparam.h>
#include <linux/random.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Grupo A6 - INE5424");
MODULE_DESCRIPTION("Localizacao espacial para VMs RISC-V");

static int vm_id = 1;
module_param(vm_id, int, 0444);
MODULE_PARM_DESC(vm_id, "ID da VM (1-24)");

#define MAX_DELTA 10
#define NUM_RSUS   4

static DEFINE_SPINLOCK(loc_lock);
static s32 g_x, g_y;
static int g_is_rsu;
static struct timer_list      g_timer;
static struct proc_dir_entry *g_proc_entry;

static const s32 INIT_X[24] = {
    500,-500, 500,-500,
    100, 200, 400, 300, 150,
   -100,-200,-400,-300,-150,
    100, 200, 400, 300, 150,
   -100,-200,-400,-300,-150,
};
static const s32 INIT_Y[24] = {
    500, 500,-500,-500,
    100, 300, 150, 400, 250,
    100, 300, 150, 400, 250,
   -100,-300,-150,-400,-250,
   -100,-300,-150,-400,-250,
};

static void timer_cb(struct timer_list *t) {
    if (!g_is_rsu) {
        s32 dx=(s32)(get_random_u32()%(2*MAX_DELTA+1))-MAX_DELTA;
        s32 dy=(s32)(get_random_u32()%(2*MAX_DELTA+1))-MAX_DELTA;
        spin_lock(&loc_lock); g_x+=dx; g_y+=dy; spin_unlock(&loc_lock);
    }
    mod_timer(&g_timer, jiffies+HZ/2);
}
static int loc_show(struct seq_file *m, void *v) {
    s32 x,y; spin_lock(&loc_lock); x=g_x; y=g_y; spin_unlock(&loc_lock);
    seq_printf(m,"x=%d y=%d\n",x,y); return 0;
}
static int loc_open(struct inode *i,struct file *f){return single_open(f,loc_show,NULL);}
static const struct proc_ops loc_ops={
    .proc_open=loc_open,.proc_read=seq_read,
    .proc_lseek=seq_lseek,.proc_release=single_release,
};
static int __init so2_init(void){
    if(vm_id<1||vm_id>24){pr_err("so2_location: vm_id invalido\n");return -EINVAL;}
    g_x=INIT_X[vm_id-1]; g_y=INIT_Y[vm_id-1]; g_is_rsu=(vm_id<=NUM_RSUS);
    g_proc_entry=proc_create("so2_location",0444,NULL,&loc_ops);
    if(!g_proc_entry) return -ENOMEM;
    timer_setup(&g_timer,timer_cb,0); mod_timer(&g_timer,jiffies+HZ/2);
    pr_info("so2_location: VM%d [%s] pos=(%d,%d)\n",
            vm_id,g_is_rsu?"RSU":"VEICULO",g_x,g_y);
    return 0;
}
static void __exit so2_exit(void){timer_delete_sync(&g_timer);proc_remove(g_proc_entry);}
module_init(so2_init); module_exit(so2_exit);
