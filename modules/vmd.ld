/* ld -r script for modules: iPXE's linker tables (.tbl.NAME.NN) in one
   section, sorted, so each table's start (00) and end (99) markers bracket
   its entries as they do in iPXE's own link. */
SECTIONS
{
    .tbl 0 : { *(SORT_BY_NAME(.tbl.*)) }
}
