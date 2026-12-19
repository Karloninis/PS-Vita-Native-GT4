OUTPUT_FORMAT("elf32-ntradlittlemips")
OUTPUT_ARCH(mips)
ENTRY(_start)
PHDRS { text PT_LOAD; }
SECTIONS
{
  . = 0x00100000;
  .text : { *(.text.start) *(.text .text.*) } :text
  . = ALIGN(128);
  .rodata : { *(.rodata .rodata.*) } :text
  . = ALIGN(128);
  .data : { *(.data .data.*) *(.sdata .sdata.*) } :text
  _gp = . + 0x7FF0;
  . = ALIGN(128);
  __bss_start = .;
  .bss (NOLOAD) : { *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) . = ALIGN(128); } :text
  _end = .;
  /DISCARD/ : { *(.reginfo) *(.MIPS.*) *(.note*) *(.comment) *(.pdr) *(.eh_frame*) *(.gnu.attributes) }
}
