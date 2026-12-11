# Bundle Record Discovery

Reference: the pinned OpenHarmony-v7.0-Release runtime's
`JSPandaFile::InitializeUnMergedPF`, its constructor, and runtime_core's
`ClassDataAccessor::EnumerateFields`. This is not independent proof of all
historical runtime semantics.

`ReadBundleRecordAttributes` discovers the single runtime entry record from
local classes in file order. Its caller establishes bundle packaging and supplies
any known loader descriptor facts. A relocated host path cannot establish
what the runtime compared.

- `L_ESModuleRecord;` supplies field values while the module remains absent.
  The outer condition is evaluated once per class, not once per field.
- Every field whose name differs from the constructor descriptor overwrites
  the module value; the callback's return does not stop field enumeration.
- The pinned comparison takes utf16_length bytes of the raw MUTF-8 name.
  Unicode normalization or decoded-string comparison would change behavior.
- A normal buffer opened with no filename receives a decimal memory-hash
  descriptor. `PathHelper::NormalizePath` preserves the empty filename,
  `JSPandaFileManager::LoadJSPandaFile` takes its descriptor from `File::GetFilename`,
  and `OpenPandaFileFromMemory` supplies `std::to_string(std::hash<void *>{}(mem))`.
  If an inspected field's comparison key contains a nondigit or is empty,
  the equality check is false for every address. The reader conservatively
  requires an exact descriptor if an inspected nonempty key consists entirely
  of digits. This proof makes no assumption about the actual memory address.
- UINT32_MAX clears the module pointer. Later classes may then supply it.
- `L_CommonJsRecord;`, `isSharedModule`, and `L_HasTopLevelAwait;` supply the
  respective flags. The shared marker intentionally has no descriptor wrapper.
- The reader rejects invalid selected references and missing values rather
  than pretending they represent empty modules. Strings are read individually
  under an allocation budget, with typed allocation failures.

Complexity is linear in records and inspected field-name bytes, plus logarithmic
regional lookup for word-encoded fields. No method bodies are loaded.

`abc_structure` accepts an exact loader descriptor via `--bundle-descriptor VALUE`
or the pinned unnamed-buffer premise via `--bundle-anonymous-buffer`. Omit the
options when no loader fact is available. Inspection still requires descriptor
evidence for a nonempty module class. The corpus inspection CLI accepts an exact descriptor
before MANIFEST and applies it to all selected Bundle files. The options leave
merged-record discovery independent of the descriptor.

For source export with an unknown descriptor, the reader checks all module
classes in one pass. A descriptor may exclude every field of an earlier class.
Every candidate field must therefore contain a valid reference to the same
module table. Conflicting tables, missing values and the reset sentinel prevent
this inference. A unique reference proves which table can be selected, while
the loader may still exclude it. The source carries an APPROXIMATE comment
and the manifest retains unresolved ownership and `bundle_descriptor_required`.
The strict completeness check rejects this output and the complete-source
cache excludes it. Explicit descriptors retain their original selection rules.

The public ArkUI `ExecuteCustomTitleAbc` reads bytes from the system file or
linked default and calls `ExecuteJs` without passing the file name. The
declarative engine forwards those bytes to `EvaluateJsCode`, whose default
filename is empty. This is one way to establish the premise at the host boundary.
[ArkUI loader](https://github.com/openharmony/arkui_ace_engine/blob/21b150e7bb1d5308846f8e5be8ef0482fb433315/frameworks/core/components_ng/pattern/container_modal/container_modal_utils.cpp#L25-L62)
[Declarative engine](https://github.com/openharmony/arkui_ace_engine/blob/21b150e7bb1d5308846f8e5be8ef0482fb433315/frameworks/bridge/declarative_frontend/engine/jsi/jsi_declarative_engine.cpp#L1917-L1926)
[Runtime interface](https://github.com/openharmony/arkui_ace_engine/blob/21b150e7bb1d5308846f8e5be8ef0482fb433315/frameworks/bridge/js_frontend/engine/jsi/js_runtime.h)

The Window Manager builds and installs `WebPiPContent.js` as
`/system/etc/window/resources/web_pip_content.abc`. Its Web PiP controller
passes the installed path to `SetUIContentByAbc`. The pinned `WindowImpl`
forwards the bytes and this path as the content name. `WindowSessionImpl`
passes just the bytes for this input. The ArkUI buffer initializer uses an
empty content name when one is absent. The routing code forwards that name to
`EvaluateJsCode`. The applicable inputs are therefore `--bundle-descriptor
/system/etc/window/resources/web_pip_content.abc` and
`--bundle-anonymous-buffer`, respectively. The repository sample has the same
selected module and emitted source under both premises.
[Build rule](https://github.com/openharmony/window_window_manager/blob/ba27caaa88accddcb2785a25a75815857d8b3241/resources/abc/pip/interface/BUILD.gn#L33-L47)
· [Web PiP controller](https://github.com/openharmony/window_window_manager/blob/ba27caaa88accddcb2785a25a75815857d8b3241/wm/src/web_picture_in_picture_controller.cpp#L111-L120)
· [Named window path](https://github.com/openharmony/window_window_manager/blob/ba27caaa88accddcb2785a25a75815857d8b3241/wm/src/window_impl.cpp#L844-L846)
· [Buffer-only session path](https://github.com/openharmony/window_window_manager/blob/ba27caaa88accddcb2785a25a75815857d8b3241/wm/src/window_session_impl.cpp#L2689-L2697)
· [ArkUI initializer](https://github.com/openharmony/arkui_ace_engine/blob/21b150e7bb1d5308846f8e5be8ef0482fb433315/adapter/ohos/entrance/ui_content_impl.cpp#L1284-L1304)
· [Runtime forwarding](https://github.com/openharmony/arkui_ace_engine/blob/21b150e7bb1d5308846f8e5be8ef0482fb433315/frameworks/bridge/declarative_frontend/engine/jsi/jsi_declarative_engine.cpp#L2338-L2353)

For system modules loaded as ABC buffers by N-API, the loader supplies a
different descriptor. The module manager resolves the installed ABC from the
system module key and retains that key when registering its buffer.
`ArkNativeEngine::LoadNativeModule` then formats the name as
`lib<key>.z.so/<key>.js` and passes it through `ExecuteModuleFromBuffer`.
Ark normalizes that filename and uses it as the Panda file descriptor. For
example, the `arkui.node` module is installed as `/system/etc/abc/arkui/node.abc`
and takes `--bundle-descriptor libarkui.node.z.so/arkui.node.js`. The module key
comes from the loader; the extractor's destination path may be arbitrary.
[System ABC lookup](https://github.com/openharmony/arkui_napi/blob/464170c9c1faba39f56549a13d232d51740a49d3/module_manager/native_module_manager.cpp#L1177-L1208)
· [Buffer registration](https://github.com/openharmony/arkui_napi/blob/464170c9c1faba39f56549a13d232d51740a49d3/module_manager/native_module_manager.cpp#L1508-L1559)
· [N-API descriptor](https://github.com/openharmony/arkui_napi/blob/464170c9c1faba39f56549a13d232d51740a49d3/native_engine/impl/ark/ark_native_engine.cpp#L857-L875)
· [Ark descriptor selection](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/jspandafile/js_pandafile_manager.cpp#L171-L206)

Unit coverage includes competing exact descriptors, a decimal-key collision,
descriptor exclusion even for a missing value, sentinel reset, later-class
selection, early selected-class retention, flags, unsupported profiles, bad
names and owner mismatch. The integration test checks missing, exact, and
unnamed-buffer premises on independent O0/O2 compiler outputs.
