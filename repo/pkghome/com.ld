/* A DOS .COM program (pkghome.S) as a flat binary loaded at 100h. */
OUTPUT_FORMAT(binary)
SECTIONS
{
	. = 0x100;
	.text : { *(.text) }
	/DISCARD/ : { *(.comment) *(.note*) *(.data) *(.bss) }
}
