# Vendored code

`puff.c` and `puff.h` are Mark Adler's puff, version 2.3 (21 Jan 2013), the
small inflate from zlib's `contrib/puff`:
<https://github.com/madler/zlib/tree/master/contrib/puff>

They are unchanged from upstream (byte-identical to zlib's `master` branch
when checked on 2026-12-09), under the zlib license (see the notice in
`puff.h`). Nothing else in this folder is vendored.

Neither Dependabot nor OSV-Scanner can see a copied C file, so to keep it
current check zlib's `contrib/puff` history when a zlib release comes out,
and replace both files together, updating the version and date above.
