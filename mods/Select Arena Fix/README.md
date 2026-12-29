# Select Arena Fix (deprecated)

Disabled. The PC renderer draws in call order, not inverted OT order: a name must
be added **before** its row plate so it renders on top. The shipped stage-select
rendering already does that; this mod's single hunk swapped the correct order and
hid every arena name. The patch file is kept as `select_arena_fix.patch.disabled`
and is no longer applied. Remove this folder, or leave it disabled; either way
stage names render correctly.
