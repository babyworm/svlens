# Words that a branch writes and nothing reads

A task writes a shared word under a branch. In fifteen
[circuits](designs.py) no RTL reads the word, so each launch FF that
changes it needs a row. In the four `read` circuits the same call reads
the word back, and only the sampled output `b` is scored.

To join two arms, svlens reads each word itself, and in the `hold`
circuits it fills the empty path with the earlier value. It does the same
for the unselected lanes of an `index` store, and it binds a `ref`
argument even if the callee only writes it. Counting any of these as an
RTL read made the register look like a temporary and dropped its
rows without a notice.

The [test](test_unread.py) flips one launch FF at a time over all eight
values in Icarus and requires exactly the labeled words to change. It
calls no CDC tool. Yosys is not used, because it removes unread FFs.
Icarus warns that `ref` arguments cannot be synthesized.

```sh
python3 -B bench/cdc_structural/tasks/bindings/branch_effects/words/unread/test_unread.py
```
