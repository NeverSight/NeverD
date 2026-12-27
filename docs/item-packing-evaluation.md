# Item packing evaluation

`neverd::packing` (`include/neverd/support/ItemPacking.h`) keeps arrays of
plain items in about a third of their memory. The fast route's whole-image
reading keeps every function's walk and evaluated body with it from one pass to
the next ([Fast route](architecture.md)).

| Alternative | Fit for NeverD |
| --- | --- |
| Reading the function again | What the route did before. It costs a second decode and evaluation of every function, 8 to 33% of a whole image's time. |
| A plain copy of the arrays | As fast as packing, for three times the memory. An image past the limit on kept data then reads its functions twice again. |
| LZ4 or Zstandard | A new dependency. LZ4 at its fastest level makes the same arrays about as small, at some 500 MB/s against 3 to 5 GB/s here. |
| Smaller items | Done first: an operation takes 64 bytes, a variable and a value 16. Going on would cost every reader of the items. |

## Form

Each 32-bit word of an array is compared with the same word of the item before
it, or with the one four words back where an item is shorter than that, and
kept as the bits it differs in, in none, one, two or four bytes. Addresses,
numbers of values and register places change in their low bytes from one item
to the next, and most fields do not change at all. Four words share one byte
with their lengths, which comes before the data. What is left of an array whose
size is no multiple of a word is kept as it is.

A group of four words is one table lookup of its bytes with 128-bit vectors, in
both directions. Highway owns the dispatch. The scalar form, for targets
without such a lookup, big-endian hosts and `NEVERD_ENABLE_HIGHWAY=OFF`, writes
the same bytes at half the speed and reads them back at a quarter of it.

The form is for one process: it follows the host's layout of the items, and
nothing checks it when it is read back. It is no file format.

## Cost model

Packing reads the whole array once and writes a third of it. A plain copy of
new memory costs mostly the page faults of what it writes, so writing less pays
for the lookup. Reading back costs two to three times a copy, which is small
beside the evaluation it saves. The room to pack in and to read back in belongs
to the worker and is used again.

Measure it with what the caller keeps, not with synthetic items: the share a
word takes depends on how alike neighbouring items are. In the pull request or
commit, report the whole request's time and peak memory beside the primitive's.
An image whose kept data passes the limit (`kKeptReadingBytes`) belongs to the
inputs, because only that one shows what is read twice.

## Validation boundaries

`ItemPacking.*` in `NeverDAccelerationTests` packs arrays of every small length
and of items from 1 to 72 bytes, checks the same bytes on every
supported Highway target, and puts both the items and the packed form before an
inaccessible page. Run them with Highway disabled as well. The fast route's own
tests check that a function's text does not depend on whether its reading was
kept.
