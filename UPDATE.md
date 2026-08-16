# Updating the dev container to a newer base image

Whenever `spdk-dpdk-ubuntu`'s `Dockerfile-single` changes, this project's
dev container needs to be told to pick up the new image. **Reopening the
container is not enough** - VS Code reuses the existing container as-is
unless you explicitly tell it to rebuild, so it'll silently keep running
on the old base image otherwise.

## Steps

1. Get the new base image into the tag this project's
   `.devcontainer/Dockerfile` references (`spdk-dpdk-ubuntu:26.05-local`).
   Two ways to do that, depending on what you already have:

   - **Already built and tested a candidate image under another tag**
     (e.g. `spdk-dpdk-ubuntu:26.05-builder-rc1`)? Just retag it - instant,
     no rebuild, and it's the exact bytes you already verified:
     ```
     docker tag spdk-dpdk-ubuntu:26.05-builder-rc1 spdk-dpdk-ubuntu:26.05-local
     ```
   - **Starting from a `Dockerfile-single` change you haven't built yet?**
     Rebuild it directly under the `26.05-local` tag, from the sibling repo:
     ```
     cd ../spdk-dpdk-ubuntu
     docker build -f Dockerfile-single -t spdk-dpdk-ubuntu:26.05-local .
     ```

2. In VS Code, open the Command Palette (`Ctrl+Shift+P` / `Cmd+Shift+P`)
   and run **Dev Containers: Rebuild Container**. This is the step that
   actually matters - it's what makes VS Code re-run
   `.devcontainer/Dockerfile`'s `FROM spdk-dpdk-ubuntu:26.05-local` and
   pick up whatever that tag currently points to. Verified: retagging
   `26.05-local` to new content and rebuilding picks up the change with
   zero edits to `.devcontainer/Dockerfile` itself.

3. First boot after a rebuild takes a few minutes again, same as the very
   first time you opened this project. The new base image has a fresh
   `/workspace/spdk` with no `mk/config.mk` yet, so `setup.sh` reruns
   SPDK's `./configure && make && make install` from scratch. Expected,
   not a bug.

4. If you want to confirm you're actually on the new image rather than
   trusting the rebuild happened, check something you know changed - e.g.
   after this project's most recent update:
   ```
   grep "git submodule update" /workspace/Dockerfile-single
   ```
   should show `--depth 1`.

## If you're pointing at a specific version instead of `26.05-local`

`26.05-local` is meant as the rolling "whatever I'm actively developing
against" tag, so step 1 above avoids ever having to edit
`.devcontainer/Dockerfile`. If you instead want this project pinned to a
specific released tag (e.g. testing `26.05-builder-rc1` directly, or
locking to a known-good version before a release), edit the `FROM` line in
`.devcontainer/Dockerfile` to that tag name instead, then do steps 2-3.
