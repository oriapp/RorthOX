#ifndef ISR80H_FS_H
#define ISR80H_FS_H

struct interrupt_frame;
void *isr80h_command_readdir(struct interrupt_frame *frame);

void *isr80h_command_open_long(struct interrupt_frame *frame);

void *isr80h_command_unlink(struct interrupt_frame *frame);

void *isr80h_command_mkdir(struct interrupt_frame *frame);

void *isr80h_command_rmdir(struct interrupt_frame *frame);

void *isr80h_command_rename(struct interrupt_frame *frame);

#endif
