/* WSA-Next © 2026 Marek Wesołowski - wesmar
   Shared by the machine code patches in this directory (assembled by ../asmpatch.py).

   A source file stands for the whole file it patches: an offset in its section is an address in
   the target (ELF virtual address, or RVA in a DLL). "patch" goes to an address and "end_patch"
   closes the range. Only these ranges are written to the target. "symbol" names an address in the
   original code, so the assembler encodes the calls and jumps there. Patches in one file go up in
   address order. */
    .text
image:
    .macro  symbol name, address
    .set    \name, image + \address
    .endm

    .macro  patch address
    .org    \address
    .pushsection .patches, "", %progbits
    .quad   \address
    .popsection
    .endm

    .macro  end_patch
.Lend\@:
    .pushsection .patches, "", %progbits
    .quad   .Lend\@ - image
    .popsection
    .endm
