// This module keeps track of ML tasks.
// It also displays info about DryOS tasks, and requests ML tasks to return at shutdown.
//
// Credits:
// * Indy for task information: http://groups.google.com/group/ml-devel/browse_thread/thread/26cb46acd262b953
// * AJ for the idea of shutting down ML tasks manually, rather than letting DryOS do this job

#include "dryos.h"
#include "task_utils.h"
#include "property.h"
#include "bmp.h"
#include "tskmon.h"
#include "menu.h"
#include "crop-mode-hack.h"

/* for CBRs */
#include "config.h"
#include "lens.h"

int ml_shutdown_requested = 0;

#ifndef CONFIG_VXWORKS
#ifdef CONFIG_TSKMON
#if defined(FEATURE_SHOW_CPU_USAGE) || defined(FEATURE_SHOW_TASKS)
static taskload_t tskmon_task_loads[TSKMON_MAX_TASKS];
#endif
#ifdef FEATURE_SHOW_CPU_USAGE
int show_cpu_usage_flag = 0;
#endif
#ifdef FEATURE_SHOW_TASKS
static int task_load_update_request = 0;
#endif
#endif

void task_update_loads() // called every second from clock_task
{
#ifdef CONFIG_TSKMON
    #ifdef FEATURE_SHOW_CPU_USAGE
    if (show_cpu_usage_flag)
    {
        static int k = 0; k++;
        if (k & 1) return; // update every 2 seconds
        
        int cu = tskmon_update_loads(tskmon_task_loads);
        
        #if defined(CONFIG_7D)
        int x = 500;
        #else
        int x = 50;
        #endif
        int c = cu > 800 ? COLOR_RED : cu > 300 ? COLOR_YELLOW : cu > 100 ? COLOR_CYAN : COLOR_WHITE;
        bmp_printf(FONT(FONT_MED, c, COLOR_BLACK), x, 50, "CPU: %3d.%d%% ", cu/10, cu%10);
        
        if (show_cpu_usage_flag >= 2)
        {
            int y = 50 + font_med.height;
            for (int i = 0; i < TSKMON_MAX_TASKS; i++)
            {
                int cpu_percent = show_cpu_usage_flag == 2 ? tskmon_task_loads[i].absolute : tskmon_task_loads[i].relative;
                if (cpu_percent)
                {
                    const char * name = "";
                    
                    if(i < TSKMON_MAX_TASKS-1)
                    {
                        name = get_task_name_from_id(i);
                        if (streq(name, "PowerMgr"))
                            continue;
                    }
                    else
                    {
                        name = "Interrupts";
                    }
                    char short_name[] = "           \0";
                    memcpy(short_name, name, MIN(sizeof(short_name)-2, strlen(name)));
                    int c = cpu_percent > 800 ? COLOR_RED : cpu_percent > 300 ? COLOR_YELLOW : cpu_percent > 100 ? COLOR_CYAN : (i == TSKMON_MAX_TASKS-1) ? COLOR_ORANGE : COLOR_WHITE;
                    bmp_printf(FONT(FONT_SMALL, c, COLOR_BLACK), x, y, 
                    "%s: %2d.%1d%%", 
                    short_name, cpu_percent/10, cpu_percent%10);
                    y += font_small.height;
                    if (y > 400) break;
                }
            }
            
            static int prev_y = 0;
            if (y < prev_y) bmp_fill(0, x, y, font_small.width*18, prev_y - y);
            prev_y = y;
        }
    }
    #endif
    
    #ifdef FEATURE_SHOW_TASKS
    if (task_load_update_request) // for menu
    {
        tskmon_update_loads(tskmon_task_loads);
        task_load_update_request = 0;
    }
    #endif
#endif
}
#endif

#if 0 // for debugging only (tskmon checks all tasks in background, so it shouldn't be needed)

/* manually checks peak stack usage for current task (just call it from any task) */
/* returns free stack space */
int task_check_stack()
{
    struct task_attr_str task_attr;
    int id = current_task->taskId;

    /* works, gives the same result as DryOS routine, so... let's just use the DryOS one
     *
//#ifdef CONFIG_TSKMON
    tskmon_stack_check(id);
    msleep(50); // wait until the task is rescheduled, so tskmon can check it
    uint32_t stack_used = 0;
    uint32_t stack_free = 0;
    tskmon_stack_get_max(id, &stack_used, &stack_free);
    bmp_printf(FONT_MED, 0, 0, "free: %d used: %d", stack_free, stack_used);
    return stack_free;
//#elif !defined(CONFIG_VXWORKS)
    */
    
    int r = get_task_info_by_id(1, id, &task_attr);
    if (r == 0)
    {
        int free = task_attr.size - task_attr.used;
        bmp_printf(FONT(FONT_MED, free ? COLOR_WHITE : COLOR_RED, COLOR_BLACK), 0, 0, "%s: stack free: %d used: %d   ", get_task_name_from_id(id), free, task_attr.used);
        return free;
    }
    return -1;
    //#endif
}
#endif

#ifdef FEATURE_SHOW_TASKS
static int tasks_show_flags = 0;

MENU_SELECT_FUNC(tasks_toggle_flags)
{
    #ifdef CONFIG_TSKMON
    menu_numeric_toggle(&tasks_show_flags, delta, 0, 3);
    #else
    menu_numeric_toggle(&tasks_show_flags, delta, 0, 1);
    #endif
}

MENU_UPDATE_FUNC(tasks_print)
{
    if (!info->can_custom_draw)
        return;

    info->custom_drawing = CUSTOM_DRAW_THIS_MENU;
    
#if defined(CONFIG_VXWORKS)

    if (entry->selected) 
    {
        bmp_fill(40, 0, 0, 720, 480);
    }

    static int task_info[100];
    static int tasks[100];
    int N = get_active_task_list(tasks, 100);
    int x = 5, y = 5;
    bmp_printf(FONT_MED, x, y, (tasks_show_flags & 1) ? "Canon tasks" : "ML tasks");
    y += font_med.height;
    
    for (int i = 0; i < N; i++)
    {
        get_task_info(tasks[i], task_info);
        
        char *name = (char *)task_info[1] + 1;
        char short_name[] = "             \0";
        memcpy(short_name, name, MIN(sizeof(short_name)-2, strlen(name)));

        // Canon tasks are named in uppercase (exception: idle); ML tasks are named in lowercase.
        int is_canon_task = (name[0]  < 'a' || name[0] > 'z' || name[1]  < 'a' || name[1] > 'z');
        if((tasks_show_flags & 1) != is_canon_task)
        {
            continue;
        }

        int stack_size = task_info[10]; // from task_create calls
        int stack_unused_maybe = task_info[13];
        int mem_percent = 100 - stack_unused_maybe * 100 / stack_size; // seems OK, when higher than 100, camera no longer boots
        bmp_printf(SHADOW_FONT(FONT(FONT_MED, mem_percent < 50 ? COLOR_WHITE : mem_percent < 90 ? COLOR_YELLOW : COLOR_RED, 40)), 
            x, y, "%s: p=%d m=%d%%", 
            short_name, task_info[2], mem_percent);
        y += font_med.height - 1;
        if (y > 460)
        {
            x += 360;
            y = 10;
        }
    }

#else // DryOS - https://groups.google.com/forum/#!msg/ml-devel/JstGrNJiuVM/2L1QZpZ7F4YJ

    #ifdef CONFIG_TSKMON
    task_load_update_request = 1; // will update at next second clock tick
    #endif

    if (entry->selected) 
    {
        bmp_fill(38, 0, 0, 720, 480);
    }

    int task_id;
    unsigned int r;
    struct task_attr_str task_attr;
    char *name;
    extern unsigned int task_max;

    // wait_id: 0=sleep, 1=sem, 2=flg/event, 3=sendmq, 4=recvmq, 5=mutex
    // state: 0=ready, 1=wait, 2=susp, other=wait+s

    int x = 5;
    int y = 5;

    bmp_printf(FONT_MED, x, y, 
        tasks_show_flags == 0 ? "ML tasks" :
        tasks_show_flags == 1 ? "Canon tasks" :
        tasks_show_flags == 2 ? "ML tasks (CPU)" :
                                "Canon tasks (CPU)"
        );
    y += font_med.height;

    int total_tasks = 0;
    for (task_id = 1; task_id <= (int)task_max; task_id++)
    {
        r = get_task_info_by_id(1, task_id, &task_attr);
        if (r == 0)
        {
            total_tasks++;

            if (task_attr.name != NULL)
            {
                name = task_attr.name;
            }
            else
            {
                name = "?";
            }

            // Canon tasks are named in uppercase (exceptions: idle, init, init1); ML tasks are named in lowercase.
            int is_canon_task = (name[0] < 'a' || name[0] > 'z' || streq(name, "idle") || streq(name, "systemtask"));
            if((tasks_show_flags & 1) != is_canon_task)
            {
                continue;
            }

            char short_name[] = "                    \0";
            
            memcpy(short_name, name, MIN(sizeof(short_name)-2, strlen(name)));

            #ifdef CONFIG_TSKMON
            /* print stack/cpu usage details */
            if(tasks_show_flags & 2)
            {
                int cpu_percent_abs = tskmon_task_loads[task_id].absolute / 10;
                int cpu_percent_abs_dec = tskmon_task_loads[task_id].absolute % 10;
                int cpu_percent_rel = tskmon_task_loads[task_id].relative / 10;
                int cpu_percent_rel_dec = tskmon_task_loads[task_id].relative % 10;
                
                bmp_printf(SHADOW_FONT(FONT(FONT_SMALL, cpu_percent_rel < 50 ? COLOR_WHITE : cpu_percent_rel < 90 ? COLOR_YELLOW : COLOR_RED, 38)), x, y, 
                "%3d %s: a=%2d.%1d%% r=%2d.%1d%%\n", 
                task_id, short_name, cpu_percent_abs, cpu_percent_abs_dec, 0, cpu_percent_rel, cpu_percent_rel_dec, 0);
            }
            else
            {
                uint32_t stack_used = 0;
                uint32_t stack_free = 0;
                
                tskmon_stack_check(task_id);
                tskmon_stack_get_max(task_id, &stack_used, &stack_free);
                
                int mem_percent = stack_used * 100 / task_attr.size;
                
                uint32_t color = mem_percent < 50 ? COLOR_WHITE : mem_percent < 90 ? COLOR_YELLOW : COLOR_RED;
                
                if(stack_free == 0)
                {
                    color = 50;
                }
                
                bmp_printf(SHADOW_FONT(FONT(FONT_SMALL, color, 38)), x, y, 
                "%3d %s: p=%2x w=%2x m=%2d%% %d\n", 
                task_id, short_name, task_attr.pri, task_attr.wait_id, mem_percent, 0, task_attr.state);
            }
            #else
                int mem_percent = task_attr.used * 100 / task_attr.size;
                bmp_printf(SHADOW_FONT(FONT(FONT_SMALL, task_id >= 99 ? COLOR_RED : COLOR_WHITE, 38)), x, y, 
                "%3d %s: p=%2x w=%2x m=%2d%% %d\n", 
                task_id, short_name, task_attr.pri, task_attr.wait_id, mem_percent, 0, task_attr.state);
            #endif

            #if defined(CONFIG_60D) || defined(CONFIG_7D) || defined(CONFIG_DIGIC_V) || defined(CONFIG_DIGIC_678X)
            y += font_small.height - ((tasks_show_flags & 1) ? 1 : 0); // too many tasks - they don't fit on the screen :)
            #else
            y += font_small.height;
            #endif
            if (y > 460)
            {
                x += 360;
                y = 10 + font_med.height;
            }
            if (x > 710) // there is no more space, give up
                break;
        }
    }
    bmp_printf(
        FONT(FONT_MED, COLOR_GRAY(30), COLOR_BLACK), 
        720 - font_med.width * 9, 5, 
        "[%d/%d]", total_tasks, task_max
    );
#endif
}
#endif

#ifdef FEATURE_GPS_TWEAKS
#include "gps.h"
#endif

static void __attribute__((unused)) leds_on(void)
{
    _card_led_on();
//    info_led_on(); // crashes on 5D2, 500D, possibly also 50D
    delayed_call(20, leds_on, 0);
}

/* to refactor with CBR */
extern int module_shutdown();

static void __attribute__((unused)) ml_shutdown(void)
{
#ifdef CONFIG_RP
    // FIXME: this should be promoted to a FEATURE flag,
    // or the shutter close feature should be directly
    // added here, or both:

    extern void platform_pre_shutdown();
    platform_pre_shutdown();
#endif

    check_pre_shutdown_flag();
#ifdef FEATURE_CROP_MODE_HACK
    movie_crop_hack_disable();
#endif
    ml_shutdown_requested = 1;

#ifdef FEATURE_DISK_LOG
    // trigger final write for logging, disk_write_task() in log.c
    extern struct semaphore *log_disk_sem;
    if (log_disk_sem != NULL)
        give_semaphore(log_disk_sem);
#endif

    restore_af_button_assignment_at_shutdown();
#ifdef FEATURE_GPS_TWEAKS
    gps_tweaks_shutdown_hook();
#endif    
    config_save_at_shutdown();
#if defined(CONFIG_MODULES)
    module_shutdown();
#endif
}

#ifdef CONFIG_R8
/* v17: pure-RAM property recording only inside property callbacks.
 * Never write SD, never call ml_shutdown()/module_shutdown()/info_led_on()/delayed_call()
 * in PropMgr/timer context.
 * - PROP_ABORT (0x80010002): -1 (0xFFFFFFFF) is the boot/init value ("-1 = init" per ML comment,
 *   and Canon TerminateChangeCBR 0xE0103CF2-0xE0103D0E takes non-shutdown branch for -1).
 * - 0x8002005B: 32-bit status/flag word on R8 (ROM 0xE0306472 bit tests), not a shutdown enum.
 * - PROP_TERMINATE_SHUT_REQ (0x80010001): only 3 ("execute") marks committed shutdown;
 *   0 (request/init) and 4 (cancel) must never trigger ml_shutdown() on R8. */
#define R8_SHUT_RING_SIZE 64
static volatile uint32_t r8_shut_ring[R8_SHUT_RING_SIZE][3]; /* {ms, property, value} */
static volatile uint32_t r8_shut_ring_pos = 0;
static volatile uint32_t r8_shut_s1 = 0;            /* latest 0x80010001 */
static volatile uint32_t r8_shut_s2 = 0xFFFFFFFFu;  /* latest 0x80010002 */
static volatile uint32_t r8_shut_s3 = 0;            /* latest 0x8002005B */
static volatile uint32_t r8_real_off_save_req = 0;
static volatile uint32_t r8_real_off_save_done = 0;

static void r8_record_shut_prop(uint32_t prop, uint32_t val)
{
    uint32_t i = r8_shut_ring_pos;
    if (i < R8_SHUT_RING_SIZE)
    {
        uint32_t ms = get_ms_clock();
        r8_shut_ring[i][0] = ms;
        r8_shut_ring[i][1] = prop;
        r8_shut_ring[i][2] = val;
        r8_shut_ring_pos = i + 1;
    }
}

int r8_shutdown_consume_save_request(void)
{
    if (r8_real_off_save_req && !r8_real_off_save_done)
    {
        r8_real_off_save_done = 1;
        return 1;
    }
    return 0;
}

void r8_shut_log_dump_r8(const char *path)
{
    FILE *f = FIO_CreateFile(path);
    if (!f) return;
    char line[160];
    int n = snprintf(line, sizeof(line),
        "SHUT_R8 v17 ring_pos=%d sh=%d s1=%x s2=%x s3=%x\r\n",
        (int)r8_shut_ring_pos, (int)ml_shutdown_requested,
        (unsigned)r8_shut_s1, (unsigned)r8_shut_s2, (unsigned)r8_shut_s3);
    if (n > 0)
    {
        if (n > (int)sizeof(line)) n = (int)sizeof(line);
        FIO_WriteFile(f, line, (unsigned)n);
    }
    uint32_t total = r8_shut_ring_pos;
    if (total > R8_SHUT_RING_SIZE) total = R8_SHUT_RING_SIZE;
    for (uint32_t i = 0; i < total; i++)
    {
        n = snprintf(line, sizeof(line), "%02d ms=%d p=%x v=%x\r\n",
            (int)i, (int)r8_shut_ring[i][0],
            (unsigned)r8_shut_ring[i][1], (unsigned)r8_shut_ring[i][2]);
        if (n > 0)
        {
            if (n > (int)sizeof(line)) n = (int)sizeof(line);
            FIO_WriteFile(f, line, (unsigned)n);
        }
    }
    FIO_CloseFile(f);
}
#endif

PROP_HANDLER(PROP_TERMINATE_SHUT_REQ)
{
    /* 0=request, 3=execute, 4=cancel */
#ifdef CONFIG_R8
    uint32_t v = buf ? buf[0] : 0xFFFFFFFFu;
    r8_record_shut_prop(property, v);
    r8_shut_s1 = v;
    if (v == 3u)
    {
        /* True committed shutdown execute only; config save deferred to r8_diag_task (task context). */
        ml_shutdown_requested = 1;
        r8_real_off_save_req = 1;
    }
    else
    {
        /* 0=request/init, 4=cancel: keep ML running, never trigger ml_shutdown() */
        ml_shutdown_requested = 0;
    }
#else
    if (buf[0] == 0)
    {
        /* keep the LEDs on until shutdown completes */
        info_led_on();
        delayed_call(20, leds_on, 0);

        ml_shutdown();
    }
#endif
}

PROP_HANDLER(PROP_ABORT)
{
    /* emergency stop - do not save properties */
    /* -1 = init, 1 = trigger */
#ifdef CONFIG_R8
    /* Pure RAM logging only: -1 at boot init must never trigger module_shutdown or ml_shutdown. */
    uint32_t v = buf ? buf[0] : 0xFFFFFFFFu;
    r8_record_shut_prop(property, v);
    r8_shut_s2 = v;
#else
    if (buf[0] == 1)
    {
        /* 5D3: this prevents RING and RASEN from being saved
         * when opening battery door (check with e.g. PROP_VIDEO_SYSTEM) */
#ifdef CONFIG_5D3
        extern int terminateAbort_save_settings;
        terminateAbort_save_settings = 0;
#endif

        /* keep the LEDs on until shutdown completes */
        info_led_on();
        delayed_call(20, leds_on, 0);

        #if defined(CONFIG_MODULES)
        /* if no hard crash, load the modules after taking the battery out */
        module_shutdown();
        #endif
    }
#endif
}

#if defined(CONFIG_DIGIC_8X)
PROP_HANDLER(PROP_SHUTDOWN_REASON)
{
#ifdef CONFIG_R8
    /* Pure RAM logging only: on R8 this property is a 32-bit status/flag word, not a shutdown enum. */
    uint32_t v = buf ? buf[0] : 0u;
    r8_record_shut_prop(property, v);
    r8_shut_s3 = v;
#else
    DryosDebugMsg(0, 15, "SHUTDOWN REASON %d", buf[0]);
    if (buf[0] != 0)  ml_shutdown();
#endif
}
#endif

#if 0
static int task_holding_bmp_lock = 0;
static int line_holding_bmp_lock = 0;
static char func_holding_bmp_lock[50] = "";

int CheckBmpAcquireRecursiveLock(void* lock, int line, const char* func)
{
    char* task_name = get_current_task_name();
    
    // just a warning, sometimes we can't get without it (e.g. at redraw), but it's best to avoid
    /*
    if (streq(task_name, "GuiMainTask"))
    {
        int x = 100;
        bmp_puts(FONT_MED, &x, &x, "BMP_LOCK GMT");
    }*/
    
    // this is really bad - don't ever try to block property handling task!
    if (streq(task_name, "PropMgr"))
    {
        extern int current_prop_handler;
        char msg[50];
        snprintf(msg, sizeof(msg), "BMP_LOCK PROP %x!!!", current_prop_handler);
        int x = 100;
        bmp_puts(FONT_MED, (unsigned int *)&x, (unsigned int *)&x, msg);
        beep();
        info_led_blink(20,50,50);
        ASSERT(0);
    }

    int wait = 2000;
    int r;
    while ((r = (int)AcquireRecursiveLock(lock, wait)))
    {
        char msg[100];
        snprintf(msg, sizeof(msg), "%s:%s:%d:\nRLock held by %s:%s:%d  ", get_current_task_name(), func, line, get_task_name_from_id(task_holding_bmp_lock), func_holding_bmp_lock, line_holding_bmp_lock);//, get_task_name_from_id(task_holding_bmp_lock));
        int x = 100;
        bmp_puts(FONT_MED, (unsigned int *)&x, (unsigned int *)&x, msg);
        ml_assert_handler(msg, __FILE__, __LINE__, __func__);
        wait = 0;
    }
    task_holding_bmp_lock = current_task->taskId;
    line_holding_bmp_lock = line;
    snprintf(func_holding_bmp_lock, sizeof(func_holding_bmp_lock), func);
    return r;
}

int CheckBmpReleaseRecursiveLock(void* lock)
{
    int r = (int)ReleaseRecursiveLock(lock);
    //~ task_holding_bmp_lock = -1;
    //~ char msg[50] = "                  ";
    //~ int x = 100;
    //~ bmp_puts(FONT_LARGE, &x, &x, msg);
    return r;
}
#endif

#ifdef CONFIG_R8
#include "notify_box.h"

uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size,
                               void *entry, void *arg, void **stack_mem)
{
    uint8_t *mem = malloc(stack_size + 16);
    if (!mem)
    {
        NotifyBox(5000, "%s: task not created (malloc failed)", name);
        return 0;
    }

    uint8_t *stack_base = (uint8_t *)(((uint32_t)mem + 7) & ~7);   /* 8-byte aligned stack base (lowest address) */

    int id = create_task_internal(entry, arg, stack_base, stack_size, prio, 0, name);
    if (id == -1)               /* bad priority or no free task slot  */
    {
        free(mem);
        NotifyBox(5000, "%s: task not created (bad priority or no free task slot)", name);
        return 0;
    }

    start_task_internal(id);
    *stack_mem = mem;
    return (uint32_t)id << 1;   /* same as task_create() */
}

/* v15: R8 kernel-safe task creation with zero TH_assert paths and built-in RAM telemetry.
 * Verified against R8 1.5.0 ROM disassembly:
 *  - task_create (0xE086BF26) calls TH_assert("SystemIF::KerTask.c", line 209) at 0xE086BF9E
 *    whenever create_task_internal returns -1, and returns 5.
 *  - create_task_internal (0xE04BF440) itself NEVER calls TH_assert: bad prio or allocation
 *    failure returns -1. Arguments: r0=entry, r1=arg, r2=stack_ptr, r3=stack_size,
 *    stack args: [sp]=prio, [sp+4]=flags, [sp+8]=name (matches src/tasks.h prototype).
 *  - start_task_internal (0xE04BF56A) takes raw task id and resumes it; task_create returns id<<1.
 *  - When stack_ptr != 0, 0xE011A50C skips kernel stack pool allocation and clears pool bit in
 *    TCB [+0x4a] so task exit will not free it to the kernel stack pool.
 *  - RAM stats (read-only here, no side effects):
 *      [0x4478] = stack pool total bytes (0xE2200)
 *      0xEB7A8  = stack pool handle (flags=2 stats enabled by 0xE0170E84):
 *                 +0x18 (0xEB7C0) peak allocated bytes
 *                 +0x1C (0xEB7C4) current allocated bytes
 *                 +0x20 (0xEB7C8) current allocated stack count
 *      [0x4448] = TCB array base, [0x4488] = max TCB slots (199), stride 0x5C (0xE011A3F2)
 *      [0x444C] = free TCB list head (0 when empty), node next ptr at +4 (0xE0171030/0xE0171094)
 */
struct r8_task_trace_rec
{
    uint32_t tag;
    char     name[24];
    uint32_t prio;
    uint32_t stack_size;
    uint32_t status;     /* 0=kernel stack pool, 1=ML heap external stack fallback, 2=clean fail (no assert) */
    int32_t  id;
    uint32_t ft_before;  /* free TCB slots before */
    uint32_t pu_before;  /* stack pool allocated bytes before */
    uint32_t pc_before;  /* stack pool allocated stack count before */
    uint32_t ft_after;   /* free TCB slots after */
};

#define R8_TASK_TRACE_MAX 40
static struct r8_task_trace_rec r8_task_trace[R8_TASK_TRACE_MAX];
static volatile int r8_task_trace_n = 0;

static uint32_t r8_free_tcb_count(void)
{
    uint32_t tcb_base = *(volatile uint32_t *)(uintptr_t)0x4448u;
    uint32_t tcb_max  = *(volatile uint32_t *)(uintptr_t)0x4488u;
    uint32_t head     = *(volatile uint32_t *)(uintptr_t)0x444Cu;
    uint32_t limit    = (tcb_max > 0 && tcb_max <= 1024u) ? tcb_max : 199u;
    uint32_t count    = 0;

    while (head != 0 && count < limit)
    {
        if (head < tcb_base || head >= tcb_base + limit * 0x5Cu)
            break;
        if (((head - tcb_base) % 0x5Cu) != 0)
            break;
        count++;
        head = *(volatile uint32_t *)(uintptr_t)(head + 4u);
    }
    return count;
}

volatile int r8_ml_heap_ready = 0;

uint32_t task_create_r8_safe(const char *name, uint32_t prio, uint32_t stack_size,
                             void *entry, void *arg, uint32_t tag)
{
    uint32_t ft_before = r8_free_tcb_count();
    uint32_t pu_before = *(volatile uint32_t *)(uintptr_t)0xEB7C4u;
    uint32_t pc_before = *(volatile uint32_t *)(uintptr_t)0xEB7C8u;
    uint32_t status    = 2;
    uint8_t *heap_blk  = 0;
    int id             = -1;
    const char *tname  = name ? name : "ml_t";
    uint32_t in_isr    = *(volatile uint32_t *)(uintptr_t)0x100Cu;

    /* Never create tasks or call malloc from ISR context. */
    if (in_isr != 0u)
        return 0u;

    /* 1) Preferred path once _mem_init() has run: external stack from ML's malloc()
     *    pool. Kernel-native create_task_internal(stack_ptr != 0) skips the stack pool
     *    and clears TCB [+0x4a] pool bit so task exit never returns it to stack pool. */
    if (r8_ml_heap_ready && prio < 34u && stack_size > 0 && entry != 0)
    {
        heap_blk = (uint8_t *)malloc(stack_size + 32u);
        if (heap_blk)
        {
            void *stack_base = (void *)(((uint32_t)heap_blk + 7u) & ~7u);
            id = create_task_internal(entry, arg, stack_base, stack_size, prio, 0, tname);
            if (id != -1)
            {
                status = 1;  /* external ML heap stack */
            }
            else
            {
                free(heap_blk);
                heap_blk = 0;
            }
        }
    }

    /* 2) Fallback (before _mem_init, or malloc failed): kernel stack pool via
     *    create_task_internal directly (returns -1 cleanly, never TH_asserts). */
    if (id == -1 && prio < 34u && stack_size > 0 && entry != 0)
    {
        id = create_task_internal(entry, arg, 0, stack_size, prio, 0, tname);
        if (id != -1)
            status = 0;  /* kernel stack pool */
        else
            status = 2;  /* clean fail, no assert */
    }

    if (id != -1)
        start_task_internal(id);

    int idx = __sync_fetch_and_add(&r8_task_trace_n, 1);
    if (idx >= 0 && idx < R8_TASK_TRACE_MAX)
    {
        struct r8_task_trace_rec *r = &r8_task_trace[idx];
        memset(r, 0, sizeof(*r));
        r->tag = tag;
        snprintf(r->name, sizeof(r->name), "%s", tname);
        r->prio = prio;
        r->stack_size = stack_size;
        r->status = status;
        r->id = id;
        r->ft_before = ft_before;
        r->pu_before = pu_before;
        r->pc_before = pc_before;
        r->ft_after = r8_free_tcb_count();
    }

    return (id != -1) ? ((uint32_t)id << 1) : 0u;
}

void task_trace_dump_r8(const char *path)
{
    FILE *f = FIO_CreateFile(path);
    if (!f) return;

    char line[256];
    int n = snprintf(line, sizeof(line),
        "R8TASKTRACE v17 pool_tot=%x pool_used_now=%x pool_cnt_now=%x pool_peak=%x free_tcb_now=%d tcb_max=%d records=%d\r\n",
        (unsigned)*(volatile uint32_t *)(uintptr_t)0x4478u,
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C4u,
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C8u,
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C0u,
        (int)r8_free_tcb_count(),
        (int)*(volatile uint32_t *)(uintptr_t)0x4488u,
        (int)r8_task_trace_n);
    if (n > 0)
    {
        if (n > (int)sizeof(line)) n = (int)sizeof(line);
        FIO_WriteFile(f, line, (unsigned)n);
    }

    int total = r8_task_trace_n;
    if (total > R8_TASK_TRACE_MAX) total = R8_TASK_TRACE_MAX;
    for (int i = 0; i < total; i++)
    {
        struct r8_task_trace_rec *r = &r8_task_trace[i];
        n = snprintf(line, sizeof(line),
            "%02d tag=%08x name=%s prio=%x ssz=%x st=%d id=%d ft=%d->%d pu=%x pc=%x\r\n",
            i, (unsigned)r->tag, r->name, (unsigned)r->prio, (unsigned)r->stack_size,
            (int)r->status, (int)r->id,
            (int)r->ft_before, (int)r->ft_after,
            (unsigned)r->pu_before, (unsigned)r->pc_before);
        if (n > 0)
        {
            if (n > (int)sizeof(line)) n = (int)sizeof(line);
            FIO_WriteFile(f, line, (unsigned)n);
        }
    }
    FIO_CloseFile(f);
}

void r8_task_stats_line(char *buf, uint32_t bufsz)
{
    extern volatile uint32_t ml_diag_pw_seq;
    extern volatile uint32_t ml_diag_pw_cb;
    extern volatile uint32_t ml_diag_pw_val;
    extern volatile uint32_t ml_diag_last_in_prop;

    snprintf(buf, bufsz,
        "ms=%d sh=%d s1=%x s2=%x s3=%x pw=%x ps=%d pcb=%d lp=%x ft=%d pu=%x pk=%x pc=%x\r\n",
        (int)get_ms_clock(), (int)ml_shutdown_requested,
        (unsigned)r8_shut_s1, (unsigned)r8_shut_s2, (unsigned)r8_shut_s3,
        (unsigned)ml_diag_pw_val, (int)ml_diag_pw_seq,
        (int)ml_diag_pw_cb, (unsigned)ml_diag_last_in_prop,
        (int)r8_free_tcb_count(),
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C4u,
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C0u,
        (unsigned)*(volatile uint32_t *)(uintptr_t)0xEB7C8u);
}
#endif