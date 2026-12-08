---
paths:
  - "formats/**"
---

# Plugin formats (VST3, Audio Unit)

- A change to state, transport, capture or the view's sizing in one format names its
  counterpart in the other (`formats/vst3`, `formats/au`): make it there too, or say in the
  commit why that format does not need it.
- A workaround for one format's hosts stays in that format's folder and leaves the other
  format's behaviour unchanged. Where the editor must behave differently, it is a setter on
  `EditorCore` whose default is what VST3 does.
- The Audio Unit view never resizes itself from inside the host's resize, and holds a size only
  while an Auto Layout host catches up (`formats/au/src/AudioUnitView.mm`).
