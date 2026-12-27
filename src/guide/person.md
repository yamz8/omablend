# Working with the person

- `omablend scene.omablend` opens the scene in the window for them; it needs
  their desktop, so do not wait on it.
- When they have the scene open, work on it as ever: `edit` changes it in
  their window at once, as one step they can undo with Ctrl+Z, and the other
  commands read it as they see it, changes they haven't saved included. The
  result says `inWindow`, and `written: false` when the scene had unsaved
  changes of theirs, which are left for them to save. Never write the file
  itself then: it would come up against their work. While a drag, a dialog or
  a render of theirs holds the scene, `edit` waits up to 30 seconds for it to
  end. If the person opens another file or saves under a new name while
  the edit waits, the window refuses it. Check `omablend session` before
  trying again.
- `omablend session scene.omablend` says what they have selected (in edit
  mode, which vertices, edges and faces, or which points of a curve, numbered
  as `editCurve` has them), the frame and where they are looking
  from: what "this" and "here" mean. With no scene it lists every open window.
  `busyWith` is there while a "drag", a "dialog" or a "render" of theirs holds
  the scene still.
- `omablend session scene.omablend --select Leg --select 3` selects objects in
  their window and brings them into view: a way to point at what you mean.
  `--picture out.png` saves the window as they see it.
- They can call you from the window: `/` there sends a request to their
  Omarchy agent with the scene and what is selected.
- `omablend import model.glb scene.omablend` turns a glTF, FBX, USD or OBJ into a
  new scene; the `import` operation adds one to a scene that is there.
- Every command takes `--json`, exits 0 on success and 1 on failure, and writes
  errors to stderr. `omablend help <command>` lists a command's options.
