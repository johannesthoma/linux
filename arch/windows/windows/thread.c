#include <linux/sched.h>
#include <linux/list.h>
#include <linux/kthread.h>
#include <windows/api.h>
#include <linux/hashtable.h>

#include "internal.h"
#if 0
/* Those are defined in linux/types.h */
#define _UINTPTR_T_DEFINED 1
#define _INTPTR_T_DEFINED 1

#include <wdm.h>
#endif

/* TODO: spin lock !!!! */
/* TODO: hashmap !!!! */
/* TODO: do NOT use the init_task.tasks task list. It causes
 * problems when a task is deleted. A task will be taken from
 * the list in __unhash_process but current is called after
 * that from within the unhashed task. Instead have a hashmap,
 * add to hashmap in win_thread_setup(). Need special case
 * when booting (return init_task()) and should not use 
 * printk (calls current) in the I/O dispatcher (I think
 * this is the only interface to Windows, maybe one day
 * there will be interrupt handlers and maybe system traps
 * as well ...). Update: add to hashmap in win_create_windows_thread()
 * there we have the struct task_struct parameter.
 */

struct a_thread {
	struct task_struct *task_struct;
	struct _KTHREAD *windows_thread;
	struct hlist_node hlist;
};

DEFINE_HASHTABLE(winthread_to_task_struct, 11);

struct thread_info *find_current_thread_info(struct _KTHREAD *windows_thread, struct thread_info *not_found)
{
	struct a_thread *a_thread;

	hash_for_each_possible(winthread_to_task_struct, a_thread, hlist, (unsigned long) windows_thread) {
		if (a_thread->windows_thread == windows_thread)
			return &a_thread->task_struct->thread_info;
        }

	/* No printk here, seems to call current() */
// DbgPrint("current called outside a valid Linux kthread! (windows_thread is %p)\n", windows_thread);

	/* We also can let it RIP. */
	/* Update: no, this is valid when booting: */
	/* or also when printk() is called from outside a Linux context */
	/* Or also: init_task is not hashed (only threads created via
	 * win_thread_setup().
	 */
	return not_found;
}

struct thread_info *win_find_current_thread_info(void)
{
	return find_current_thread_info(KeGetCurrentThread(), &init_task.thread_info);
}

struct thread_info *win_find_current_thread_info_or_null(void)
{
	return find_current_thread_info(KeGetCurrentThread(), NULL);
}

static void add_thread(struct a_thread *t)
{
	hash_add(winthread_to_task_struct, &t->hlist, (unsigned long) t->windows_thread);
}

static void del_thread(struct a_thread *t)
{
	hash_del(&t->hlist);
}

#ifdef CONFIG_HAVE_KERNEL_STACKSWAP_ENABLE
extern BOOLEAN KeSetKernelStackSwapEnable(BOOLEAN Enable);
#endif

static void __attribute__((stdcall)) win_thread_setup(void *targ)
{
	struct task_struct *t = targ;
	struct a_thread a_thread;	/* yes this is on the stack */
	int ret;
	NTSTATUS status;

	int (*threadfn)(void *);
	void *data;

	a_thread.task_struct = t;
	a_thread.windows_thread = KeGetCurrentThread();
	INIT_HLIST_NODE(&a_thread.hlist);
	add_thread(&a_thread);

	/* From here on, current should be working ... */

		/* Linux never swaps out kernel stack areas. This
		 * should fix a very rare list corruption in a
		 * wake_up() call (the list contained an element
		 * that was on a stack that was swapped out, causing
		 * list corruption).
		 */

#ifdef CONFIG_HAVE_KERNEL_STACKSWAP_ENABLE
	KeSetKernelStackSwapEnable(FALSE);
#endif

        status = KeWaitForSingleObject(t->thread_info.task_queued_event, Executive, KernelMode, FALSE, (PLARGE_INTEGER)NULL);
        if (!NT_SUCCESS(status)) {
		WARN_ONCE(1, "win_thread_setup: KeWaitForSingleObject returned %08X\n", status);
		goto out;
	}
	threadfn = t->thread_info.fn;
	data = t->thread_info.fn_arg;

	if (threadfn) {
		ret = threadfn(data);

		win_enable_preemption();
	} else {
		WARN_ONCE(1, "not a kthread function, also no fn in thread_info, giving up ...\n");
	}

out:
		/* According to Microsoft docs we must not exit a thread
		 * with stack swapping disabled, so enable it here again.
		 */
#ifdef CONFIG_HAVE_KERNEL_STACKSWAP_ENABLE
	KeSetKernelStackSwapEnable(TRUE);
#endif

	/* We're not calling current any more */
	del_thread(&a_thread);
}

	/* This has to be called (at least) on the init_task struct */

int win_initialize_task_queued_event(struct task_struct *task)
{
	task->thread_info.task_queued_event = win_allocate_memory(sizeof(struct _KEVENT));
	if (task->thread_info.task_queued_event == NULL)
		return -ENOMEM;

	KeInitializeEvent(task->thread_info.task_queued_event, SynchronizationEvent, FALSE);
	return 0;
}

int win_create_windows_thread(struct task_struct *task, struct _KTHREAD **thread_object_p)
{
	HANDLE h;
	HANDLE new_windows_process;
	NTSTATUS status;
	int retries;
	int ret;
#if 0
	OBJECT_ATTRIBUTES attr = InitializeAttributes(); or so ...
#endif

	ret = win_initialize_task_queued_event(task);
	if (ret < 0)
		return ret;

#if 0
/* TODO: Create a Process first, so we have a separate AddressSpace object */

Only if !task->flags & PF_KTHREAD

	status = NtCreateProcess(&new_windows_process, PROCESS_ALL_ACCESS, &attr, CurrentProces(), TRUE /* inherit file handles */, NULL /* no section */, NULL, NULL);

PsGetCurrentProcess()
Then OpenObject or so ...

Also: write to (EPROCESS*)process->SubSystemMinorNumber = 0x42; 
so we can finally MUX... (probably we want to code that in C not in
Assembler).

Also: PhysicalVadRoot seems to be the pmd ... or VadRoot. At least it
looks like it is encoded in the struct somehow...Update: no:

Some IdentityMap->Cr3 (also: MmGetPhysicalAddress).

#endif

	retries = 0;
	while (1) {
	        status = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, new_windows_process, NULL, win_thread_setup, (void*) task);
		if (NT_SUCCESS(status))
			break;

		if (status != STATUS_INSUFFICIENT_RESOURCES)
			return -EINVAL;	/* TODO: or so ... */

		return -ENOMEM;

/* TODO: later:
                if (KeGetCurrentIrql() == PASSIVE_LEVEL)
			msleep(100);

		retries++;
*/
	}

	if (thread_object_p)
	        status = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, NULL, KernelMode, (void**) thread_object_p, NULL);

	ZwClose(h);
	return 0;
}

	/* TODO: call this somewhere ... free_task or so */
	/* Update: call this in kthread_join() */
int win_cleanup_windows_thread(void *thread_object)
{
	NTSTATUS status;

        status = KeWaitForSingleObject(thread_object, Executive, KernelMode, FALSE, (PLARGE_INTEGER)NULL);

        if (!NT_SUCCESS(status)) {
                printk("KeWaitForSingleObject failed with status %x\n", status);
		return -EINVAL;
	}
        ObDereferenceObject(thread_object);

	return 0;
}

void win_wake_up_task(struct task_struct *t)
{
	KeSetEvent(t->thread_info.task_queued_event, 0, FALSE);
}

void win_put_task_to_sleep(struct task_struct *t)
{
	NTSTATUS status;

	if (t->thread_info.preempt_count != 0)
		win_enable_preemption();

        status = KeWaitForSingleObject(t->thread_info.task_queued_event, Executive, KernelMode, FALSE, (PLARGE_INTEGER)NULL);
	if (!NT_SUCCESS(status))
		WARN_ONCE(1, "win_put_task_to_sleep: KeWaitForSingleObject returned %08X\n", status);

	/* ok woken up, continue execution */
	if (t->thread_info.preempt_count != 0)
		win_disable_preemption();
}

void win_set_realtime_priority(struct task_struct *t)
{
	if (t == NULL)
		return;

	KeSetPriorityThread(t->thread_info.windows_thread, LOW_REALTIME_PRIORITY);
}
