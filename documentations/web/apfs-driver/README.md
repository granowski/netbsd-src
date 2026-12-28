# APFS driver documentation (NetBSD, `sys/fs/apfs`)

This set describes the implementation-level behavior of the NetBSD APFS driver, read-only and read-write, object by object. It follows the concepts of the Apple File System Reference and points to the source in `sys/fs/apfs`.

Open `index.html` first. Each page lists the functions it covers, the on-disk structures it reads or writes, and the open questions at the end.

### Layout

- `index.html`: entry point and reading order.
- `style.css`: shared stylesheet (light-blue blueberry theme, same as `../style.css`).
- `pages/*.html`: one page per concept (29 pages).
- `images/*.svg`: diagram sources.
- `images/*.png`: rendered diagrams used by the pages.

### Pages

- Object model, object maps, checksums and object types: `object-model.html`, `object-maps.html`, `checksums-and-object-types.html`
- Mount, checkpoints and container: `container-superblock.html`, `checkpoints.html`, `mount-and-unmount.html`, `volume-superblock.html`
- Trees: `btrees.html`, `btree-nodes.html`, `filesystem-tree.html`
- Files and directories: `inodes-and-directories.html`, `file-extents-and-data.html`, `name-hashing-and-unicode.html`, `volume-kinds-and-names.html` (case-sensitive and case-insensitive volumes, the shared directory key, the name mode, with diagrams), `ownership-and-permissions.html`
- Space and transactions: `space-manager.html`, `free-queue-and-reaper.html`, `space-accounting.html` (how transactions, queues, the main area and the internal pool fit together, with the algorithms), `internal-pool.html` (what the pool is, why its size follows the disk size, the three free-queue slots), `checkpoint-rings.html` (the descriptor and data rings, what has to fit in them and why their sizes matter), `transactions-and-reservations.html`, `commit-path.html`, `checkpoint-file-tree.html`
- Modes and features: `read-only-vs-read-write.html`, `snapshots-clones-encryption-status.html`, `sealed-volumes-and-integrity.html`
- VFS and testing: `vfs-vnode-ops.html`, `testing.html`, `glossary.html`

### Regenerating images

The SVG files are the source of truth. The PNG files were rendered on macOS with the built-in `qlmanage` and `sips` tools. If `rsvg-convert` is installed, it renders the SVG files more faithfully and is preferred for new PNG output.

### Status

The pages describe the current source. Features that are read-only or absent are marked as such on each page. The pages were written from source reading and have not been checked by rendering in a browser or by a NetBSD test run.
