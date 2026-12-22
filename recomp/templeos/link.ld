ENTRY(_start)
SECTIONS {
  . = 0; __image_start = .;
  .text : { KEEP(*(.text.start)) *(.text .text.*) }
  .rodata : { *(.rodata .rodata.*) *(.eh_frame*) }
  .rela.dyn : { __rela_start = .; *(.rela.dyn .rela .rela.*) __rela_end = .; }
  .dynamic : { *(.dynamic) }
  .dynsym : { *(.dynsym) }
  .dynstr : { *(.dynstr) }
  .hash : { *(.hash) }
  .gnu.hash : { *(.gnu.hash) }
  .data : ALIGN(64) { *(.data .data.*) *(.got .got.*) *(.init_array*) }
  __file_end = .;
  .bss : ALIGN(64) { *(.bss .bss.*) *(COMMON) }
  __image_end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.interp) }
}
