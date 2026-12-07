#include <linux/linkage.h>
#include <linux/export.h>

# TODO: needed?
#        .section .entry.text, "ax"

	.global _fault_handler_mux
_fault_handler_mux:
	push %eax
	push %ecx
	push %edx
	call _win_find_current_thread_info_or_null
	pop %edx
	pop %ecx
	cmp $0, %eax
	jne 1f
	pop %eax
	jmp *_original_fault_handler(,1)
1:
	pop %eax
	jmp _asm_exc_page_fault


