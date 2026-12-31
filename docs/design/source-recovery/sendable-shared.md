# Sendable classes and shared modules

## Accepted output policy and staging

2026-10-15: V3 authorizes ArkTS-preserving output, never erasure. The approved
four increments are (I) metadata/evidence, (II) closed Sendable class projection,
(III) Sendable module reads/member environments, (IV) shared-module publication.
Generic field types require a binding-backed spelling that recompiles to the
same mask. Evidence for an imported constructor supplies that binding when
available. A module may otherwise use an erased declaration that describes
the storage mask and records that the original annotation is unavailable.
Each publication requires independent tree and
original/recovery correspondence plus actual output recompilation.

## Local module reads before target API 18

`PandaGen::LoadLocalModuleVariable` emits ordinary `ldlocalmodulevar` in a
Sendable method below API 18 and `ldsendablelocalmodulevar` starting at API 18.
The pinned interpreter's ordinary load resolves the existing module of the
current function, unwrapping a Sendable module reference through
`GetCurrentModule`. The Sendable-specific load can load and evaluate the module
when needed. Recompilation for this check therefore uses the original target
API. See the [pinned frontend](../../../references/openharmony/arkcompiler/ets_frontend/es2panda/compiler/core/pandagen.cpp#L1886)
and [pinned runtime](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/module/module_value_accessor.cpp#L107).

Dynamic `12.0.2.0` and `12.0.6.0` share the legacy local rule at ordinary
and phased input and at publication. The encoded read domain, binding slot
and Hole guard remain part of the checked input. The allowance requires a
record-backed local alias and a Sendable owner. Ordinary external reads in a
Sendable owner still fail that owner check.

### Local reads in a shared ESM

A shared ESM keeps its actual `SourceTextModule` when a Sendable function is
created. `GenerateSendableFuncModule` returns the original shared module, and
the ordinary and specialized local operations both read the same slot from
that object. Neither operation evaluates a module through a Sendable wrapper
in this case. Shared source can use the target SDK's local opcode while
preserving the slot, the TDZ check and the exception edges. The record
context supplies storage identity to both input routes. Publication
independently verifies the shared enclosure and local alias. Exact recovery of modern
isolate-heap modules still requires the encoded owner domain.
[Shared module construction](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/module/js_shared_module.cpp#L26) ·
[Runtime accessors](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/module/module_value_accessor.cpp#L107)

### Ordinary local loads in isolated Sendable code

For dynamic 13.0.1.0 and 24.0.0.0, an explicitly non-shared ESM may
contain an ordinary local load in a Sendable method. The ordinary runtime
accessor uses the existing module. The SDK can recompile the recovered
binding to a Sendable load, which can also trigger module evaluation.
Recovery assumes the same module is already loaded and evaluated in the
current runtime. The printer marks that assumption as `APPROXIMATE`.
The encoded domain, slot, guard and exception edges remain unchanged.
Unknown storage, cross-domain external reads and reversed ownership cannot
use this approximation. The [SDK round trip](../../../tests/integration/sendable_legacy_locals.mjs)
checks the local target, emitted load domain and named guards. Its Node
comparison only runs after module evaluation.

## Round 74 increment I

`abc::ClassKind` is preserved by raw class lifting and `ValueClassCreation`.
The original creation chooses the literal layout: ordinary ends in the member
split; Sendable additionally ends in a direct field-literal EntityId. The member
buffer and field buffer are separate identities. Field order, masks (including
NONE/GENERIC), and instance/static split are preserved without inventing types.
`ReadSendableMetadata` re-decodes the original occurrence, resolves that method's
regional pool, checks constructor/member record owners, then reads the direct
field reference. Key entities are sorted/deduplicated before string validation;
aliases do not cause repeated long-string scans. For one diagnostic occurrence, N counts original method instructions, referenced
literal entries and distinct key units: work is O(N log N), storage O(N), with
byte admission before allocations. Increment II's batch preparation must share
original body/literal indexes; it must not call this single-refusal wrapper once
per creation and repeatedly decode the whole creator. Nested readers receive an exclusive
remaining-budget loan; caller transfers their actual storage only after return.
Released nested string/boundary scratch can make the exact admission threshold
larger than the cumulative retained charge; tests check the real threshold and
threshold minus one, not a fabricated equality.

The shared record attributes (absent differs from false) remain bound to the
same file/record as the borrowed immutable module table. They do not make a
shared module `OrdinarySynchronous`, and do not bypass ModuleCapturePrefix,
cleanup or lazy module prerequisites.

Fixed-size SendableFailure / SharedModuleFailure witnesses are serialized in
route receipts, the two record failure JSON paths, and abc_semantic's record
view. Sendable locations distinguish original PC from working PC; the raw
metadata reader does not invent a normalized PC. Failure decoration runs only
on an actual refused occurrence. Existing first causes and resource classes
are unchanged. No symbols, owners, or names are allocated by a metadata proof.

At increment I, production gates remained: semantic lifting refused Sendable source; the source
class-site index remains ordinary-only; shared entry remains kModule/kShared;
both V3 policy predicates were disabled. The new Value kind is groundwork,
not permission to recover an ordinary lexical environment for a Sendable class.

## Target evidence

- Sendable record 28934: creator 29066@9, constructor 29121, class literal29308,
  fields29289 = taskId/NUMBER(1), instance count1; no imports, local export slot0.
- LruCache record24892: isSharedModule=true, module25407, request0
  @ohos:arkts.utils/default ArkTSUtils, local export slot0 lruCache. Its class
  creator25192@12 targets25220, class25573, fields25544 = lock_/GENERIC(32),
  books_/GENERIC(32), instance count2. The two reads25220@13/@51 are Sendable
  external module reads, not empty sendable environment allocations.

The next increment must retain both constructor [[Set]] writes for the closed
class, emit initializer-free TS field descriptions and a verified constructor
directive, then compare actual exported output recompiled by DevEco. No such
publication or round-trip is claimed by increment I.

## Increment I acceptance

Base544e0854, no commit/push/stash. Full keep-going build succeeded; fixed65/65;
new/directly changed tests5/5; targeted24/25 (pre-existing class_tree_source_test
anonymous-class regex); sweep69/70 (pre-existing family_source_cli_test).
Exploration vs explore73c/explore73cs:521/620 and565/620, no status or source/
extension drift, complete structural artifacts unchanged. Each manifest set
changes only the two target witnesses; first causes stay unchanged. Full logs
and comparisons are in /private/tmp/abcd-round74. Increment II is not started.

## Round 74 increment II: closed class publication

The common ClassMethodSites index now retains typed Sendable member/field
literals once per unique original entity. Existing immutable creator input owns
the original decoded operations; layout/finishing never re-decodes a creator per
class. Distinct field key entities are sorted/deduplicated before string reads.
The actual allocator charges shared control blocks before allocation. The
file/index owner retains this charge while class layouts borrow immutable
literals; class output does not obtain another unbudgeted buffer.

Sendable kind survives the normal class context, layout, preparation, value
operand verification and original creation/commit/exception mapping. A typed
constructor directive binds the exact method and creation pool identity. The
closed proof checks external capture targets, every member family's module
uses, heritage, omissions, initializer/definition gaps, canonical literal and
primitive type spellings; the finished and tree checks repeat it independently.
No capture guard, creation event, constructor assignment or exception edge is
removed. Resource/work failures retain their classes.

Primitive masks are emitted as storage-only TS descriptions with no initializer,
and the constructor directive is first. NONE/TYPE_REF/GENERIC remain a located
kTypeSpelling; shared module/read support remains separately gated. Newly
published Sendable output alone becomes .ets/arkts; ordinary and concurrent
records retain their existing syntax and extensions.

Acceptance uses actual engine output recompilation with DevEco's dynamic TS
parser, exact record identity and no --use-define-semantic. The independent probe
compares kind, constructor length/flags, heritage, member literal order, field
mask/order/split, ordered [[Set]], environments and module exports/requests. Node
covers ordinary calls and discriminating setter traces only; shared heap/type
checks are not verified there. See the fixture README for compiler identity,
options, hashes, scale/budget and mutation coverage.

Buffered `GETTER` and `SETTER` entries carry distinct template roles. The
pinned literal extractor refines a method whose initial kind is `NONE` from
this tag. Class preparation requires a consistent method role across all
observed templates and a native accessor signature of zero or one parameter.
The recovered member keeps its prototype or static placement, and uses the
same getter/setter syntax as an accessor installed by a class definition.
The Sendable runtime combines same-key getter and setter templates in the
original order. The round-trip test verifies both entries and their own
attributes before checking ordinary accessor behavior in Node.
[Pinned literal extractor](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/jspandafile/literal_data_extractor.cpp)
· [Pinned Sendable class definer](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/jspandafile/class_info_extractor.cpp)

Static storage requiring the frontend's static-initializer member remains a
typed preparation gate in II; no initializer is synthesized or silently dropped.
Class-field grammar also rejects constructor/static-prototype keys rather than
using MemberExpression IdentifierName rules or crashing the pinned frontend.

Malformed field descriptions are retained as typed per-literal failures in the
shared index, so an invalid mask/split/key refuses the owning class instead of
poisoning unrelated records. Resource/work exhaustion remains an index-owner
failure. The class refusal retains the field ordinal, known raw mask and leaf
field-decoder cause.

## Round 74 increments III/IV: imported types and shared initialization

Baseline 646fb819. The shared access proof is separate from ordinary synchronous
module admission. `ModuleDomain` survives raw semantics, Value IR, SymbolExpr,
creation context, guard verification and recovery. Sendable loads may throw and
commit acc only on success; a named hole check remains an ordered source read.
No external-initialization premise is synthesized. Domain and slot/binding/request
identity are rechecked at the original/working guard pair and final enclosure.
Member-root environments and ordinary nested closure environments remain distinct.
Static initializer and inherited nested-arrow module domains remain gated.

`sendable_types.cc` indexes import aliases, expression paths and field names once.
It associates an exact GENERIC field with its original instance [[Set]] and the
import-backed constructor path. This selects a recompilation spelling, not a
unique source type. No initializer, import or effect is added. Preparation and
independent verification derive the same witnesses from the finished constructor;
printing only renders witnesses already checked with the full ClassTree. Scratch
and retained witnesses are charged before reserve; sorting is O(F log F), with
string-comparison work charged by code units; expression indexing is O(E).
Printer path work is linear in the emitted type paths. Budgets remain unchanged.

The storage-only spelling is an ambient namespace containing an `unknown`
type alias. The pinned frontend's `AddFieldTypeForTypeReference` maps a
qualified type reference to GENERIC. It separately ORs all known primitive
union members into the same mask. The class name planner chooses one fresh
namespace for the whole module from its complete tree and module name
inventory. The declaration creates no runtime binding or initializer and is
included in the printer's byte and position accounting. Detached output
requires a verified spelling within its destination.

`SharedModuleProof` binds the real shared attribute/table to its record and file;
CJS, TLA, JSON and unsupported lazy requests fail explicitly. Entry recovery still
proves all effects and exports. No shared partial record is published. Import
printing rechecks the proof and includes the directive in its byte count.

For o14/24892, engine output recompiled with DevEco es2abc, `--module --merge-abc
--extension=ts --opt-level=0 --record-name=&entry/src/main/ets/utils/LruCache&`,
retains shared=true, non-CJS/non-TLA, request/import/export identities, Sendable
creation, constructor length 0, lock_/32 and books_/32 with instanceCount2, three
async members and their ordinary callback relations, no extra sendable env, two
guarded Sendable external slot-0 reads, constructor [[Set]] and four put calls in
order. The richer test probe compares these facts and async protocol counts; it
does not replace the engine's independent SSA/control/exception recovery proof.
See the fixture README for compiler identity and oracle limitations.

Acceptance for III/IV (workspace WIP, no commit): full build passed; fixed65/65;
new tests3/3; targeted105/113 (the eight registered class/captured-receiver/async
failures); CLI/corpus/failure/receipt/manifest sweep71/72 (registered family source
failure only). Stale V3 shared-policy and LruCache refusal expectations were
updated to exact new completion plus retained old-contract rejection. Both
exploration comparisons against explore74b/explore74bs report old521/620 and
source567/620, only LruCache changed, zero status regressions and zero existing
text/extension/position drift. Logs, comparison JSON and target round-trip JSON
are under `/private/tmp/abcd-round74iii/`. No held-out/full-corpus/RSS benchmark
or full-suite run was performed.

## 模块环境与发送类构造器的语义（2026-11-25）

- 锁定版 `RuntimeNewSendableEnv` 分配 Hole 初始化的共享存储，父节点取自
  当前模块。解释器和汇编解释器在成功边写入累加器及模块环境头，异常边保留
  原模块头和原寄存器状态。虽然 ISA 对分配指令标为 `acc: none`，两个运行
  时实现都有成功后的 `SET_ACC`。
- `ldsendablevar` 和 `stsendablevar` 沿模块环境的父链定位槽。读取可能
  得到 Hole，名字检查仍由原守卫负责。槽写入保留累加器。分配及读写的操作数
  校验复用词法指令解码器，并使用独立语义类型。普通帧的词法环境索引保持
  原有定义，Sendable 模块分配的结果在值分析中属于内部值。
- `ldsendableclass` 沿执行帧的普通父链抵达 `SFunctionEnv` 并读取其中
  的构造器。构造器和成员的环境由 `SendableClassDefiner` 设置。跨类槽
  读取继续使用模块身份，类自身读取需要验证实际拥有者。类创建时生成的
  函数模块保存当时的环境头，后续替换原模块环境头时仍要区分两者。
  锁定版 `GenerateSendableFuncModule` 按记录名缓存生成的模块。另一次类
  创建可能更新该模块的环境头。证明跨方法读槽时还要核对同一模块实体上的
  后续安装，创建点快照只记录该点的值。
- 值 IR 保留四种操作、操作数、分配结果的成功边及异常出口。模块环境
  拓扑复用现有父链与合流校验，并和普通帧的索引分开保存。同一方法内，
  Sendable 类创建点保留当时的模块环境头，后续分配不会更改这项记录。
  同一分配点的多次运行实例、被调用函数对模块环境的写入，以及槽值的
  初始化和源级归属仍由各自的证明负责。
- 环境分析在方法输入上校验值流一次，并独立校验每条环境转移及槽寻址。
  槽通过分配身份与索引定位。方法内的分析成本随控制流、分配和读写数量
  增长，类创建点直接访问已有环境状态。不同环境头在同一控制点汇合时，
  当前实现保守拒绝，仍待支持沿边选择实际环境头。
- 带显式构造器的 Sendable 派生类复用已有的继承、`super` 成功边和接收者
  初始化证明。打印时同时核对构造器的类创建身份、调用种类与 Sendable
  指令语义。父构造器抛异常时沿原路径传播异常。
- 在类布局准备中，静态初始化顺序复用已有的类对象 SSA 身份与有序效果
  检查。若中间写入同一个类对象，且其槽可从类创建时取得的模块环境解析，
  则依照原边核对写入、初始化器创建和调用的先后。写入有自己的效果，
  初始化器可能读取该槽。源码发布仍要求静态字段类型、模块槽观察和闭包
  类身份的对应证明。
- 一个类可在同一模块环境中连续写入多个私有槽。原始效果顺序须证明
  写入之间没有可观察操作，每个槽只初始化一次。源码发布核对完整模块
  读取普查，只有这组槽最多一个能被读取时，才由同一个源码类名称提供
  存储。参见[连续别名槽的验证](shape-restrictions-audit.md#sendable-类的连续别名槽2026-12-05)。
- 静态字段类型来自其槽描述。打印器在已有的自有属性定义处按声明顺序
  核对键并附上类型，输出一条带初值的声明。无初值字段保留定义
  `undefined` 属性的语义。普通初始化器的求值和位置映射继续由已有
  静态元素计划负责。
- 普通函数、类和字面量方法的创建继承创建者的模块。Sendable 类构造器
  与字面量方法由运行时安装生成的 Sendable 模块。方法输入把模块域与
  原始创建实体、PC 和调用 ABI 一起保存。每条导入读取仍核对其编码域、
  槽和守卫，独立方法检查可从所属记录取得创建语境。

发布核对依据锁定 `OpenHarmony-v7.0-Release` 的
`interpreter-inl.cpp`、`interpreter_assembly.cpp`、
`runtime_stubs-inl.h` 的 `RuntimeNewSendableEnv`、
`RuntimeLdSendableClass` 和 `RuntimeCreateSharedClass`，以及
`class_info_extractor.cpp` 的 `SFunctionEnv` 初始化。
真实记录、SDK 宽编码和运行样例见 `build/review/ordered-9704/`。

## Type references spelled as ESObject (2026-11-30)

The pinned frontend's `ClassDefinition::AddFieldTypeForTypeReference`
maps a type name bound in the class's own scope (a static field of the class's
own type, a nested or ambient class) to `TS_TYPE_REF`; a module-level, imported
or qualified name becomes GENERIC and an enum becomes STRING|NUMBER. Compiled
with the same es2abc, `ESObject` also maps to `TS_TYPE_REF`, and
`ESObject | undefined`, `ESObject | null` and `ESObject | number` give the same
masks as the self-typed unions (136, 72, 9).

The literal keeps only the mask, so the output marks the original annotation
as unavailable. `VerifySendableClass` admits a mask with `kTypeReference` and
without `kGeneric` for both placements, beside primitives and GENERIC.
The current printer still lacks a spelling for NONE and mixed GENERIC and
TYPE_REF masks.
Both field printing paths emit the reference before the original primitive
union members.

An unshadowed `ESObject` recompiles to TYPE_REF. A record import with the same
local name can cause the frontend to emit GENERIC instead. In that case, the
record's class naming plan reserves a fresh unqualified type alias and the
module printer declares it as `unknown`. The frontend emits TYPE_REF for this
erased alias. Its declaration has no runtime slot or effect. The planner
shares its existing name inventory with GENERIC storage spelling and
allocates distinct names when both spellings are required. Detached output
that cannot declare a needed alias retains the printing refusal.

Evidence: `tests/integration/fixtures/sendable_type_reference/chain.ts`
(self-typed static and instance fields) recovers as ArkTS, recompiles to the
same class literal and runs equal to the original class under Node.
`sendable_type_reference_cli_test` also compiles a module that imports both
`ESObject` and `$ArkStorage0` and uses both values. The recovered module retains
both bindings, and the round trip preserves TYPE_REF|NULL and
TYPE_REF|UNDEFINED for the instance and static fields. The same class also
has a GENERIC field, exercising both generated names in one module. A forged
mask 40 stays rejected in `tests/unit/source/sendable_class_test.cc`. Full
DevEco ArkTS type checking and nominal member types are outside this evidence.

### Generic static storage (2026-11-30)

The pinned `ClassDefinition::AddFieldTypeForTypeReference` derives GENERIC
from an imported, module-bound or qualified type regardless of field placement.
`SendableClassDefiner` splits the literal at its instance count and installs
each field's recorded mask on the corresponding class or instance layout.
The static definition already verified by the class initializer retains its
key, order, initializer and runtime effects. It borrows the record's existing
type-only namespace to spell the GENERIC storage bit and keeps any primitive
union members. The annotation introduces no runtime binding.

An instance field can still use a checked imported constructor spelling. Its
witness derives only from a constructor assignment to the instance, even when
a static field has the same name. Both printers use the same named fallback
where an original annotation is unavailable. Detached output that needs the
module's type declaration retains the existing refusal. No initialization or
field identity proof changes.

`sendable_type_reference_cli_test` checks imported, qualified, and module-bound
types with O0 and O2. Recompiled masks and placement, static initialization order,
own undefined storage, instance construction and same-named static and instance
storage are checked by the metadata probe and Node. A compiler-produced mixed
GENERIC/TYPE_REF field still reports its original mask.

## Guarded reads of private class slots in shared modules

The original module entry owns Sendable storage. The pinned
`GenerateSendableFuncModule` returns an existing shared module and can clone an
isolated module, where `RuntimeCreateSharedClass` installs the creator's
Sendable head. For either route, the existing allocation and record-wide write
census prove a fixed head and one class store per slot. A read can still see
Hole because an exported function can run while entry evaluation is in progress.
Synchronous shared modules now use the same conditional class-slot premise.

The module enclosure installs a private declaration only if its resolved name
is absent from the public module binding inventory. A colliding slot remains
unbound. For a verified static initializer that receives its own class,
the receiver proof can still emit `this`. Other loads must retain an actual
private declaration, the correct slot and guard name, and their original
completion. Reassignments by any other body invalidate the census. The slot
proof reuses the entry's original topology and existing class projection.
See [record and verification evidence](status.md).

## Static initializer reads of the class receiver

In the pinned interpreter, DEFINEMETHOD passes the creator's original module
to RuntimeDefineMethod. A depth-zero LDSENDABLEVAR reads that module's
Sendable head. The module's class projection already records the exact
store whose class value dominates the original static invocation, with the
same receiver and original environment. The record write census closes
head replacement and stores from other bodies. The initializer borrows only
the slot of that invocation. This proof does not give a shared module the
ordinary module's private-name adapter or establish any sibling slot.

The existing phased reader seeds Language for those normal read commits.
Source building uses the checked load and guard correspondence with the
same initializer context, and independently checks the native `this` and
owner at publication. The original pure receiver retains source boundaries
without creating a native throw action. The class name is retained using
the original runtime class name, including classes whose other bodies never
read a class name. The write census indexes only method positions with
Sendable reads, in record order, and never copies the creator graph.

The independently compiled checks use O0 and O2. The shared test compares
the static instance's constructor identity using Node. The class and module
probes keep identical facts apart from private environment allocation when
it becomes unnecessary in those fixtures. A separate class
slot before its write retains refusal. This proof requires the existing
checked guard correspondence for source emission. Untested surfaces include
equivalent unguarded reads and arbitrary Ark VM exception paths.

### Fixed receiver scratch in native field expressions

A checked class-slot load can yield the exact same receiver several times
inside a static field initializer. Register allocation can save one read in a
private temporary between two operands. Native field syntax has no access to
the surrounding static block's private bindings. The snapshot planner uses
its existing definition coverage and committed effects to propagate the
inert `this` of the same method owner to its unique field use. This does not
require nearest-observation pairing for the fixed receiver. Storage elision
still verifies private reads and writes, name resolution and unchanged
exception/cleanup context. Other operands use the ordinary motion proof,
including the order of property getters and coercions. The binding planner
consumes the same recovery topology and publishes the usual checked
replacement, without adding a source form or lowering.

### Guarded Sendable imports in ordinary legacy code

For dynamic 12.0.6 under Language Source V10, an ordinary function in
an explicitly isolated ESM may contain a Sendable external load. The
[pinned runtime](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/module/module_value_accessor.cpp#L388)
uses the same indexed binding on the eager path, but only the ordinary
accessor consults the hot reload manager. Recovery assumes a resolved
index binding without hot replacement. It labels that assumption at the
read and marks the record approximate. Strict publication still refuses it.

Normal and phased input retain the encoded domain and initialization
guard. Publication rechecks the regular import index, alias and loading
mode. Namespace imports, local slots, shared or unknown storage, lazy
loads and unguarded imports cannot use this rule. The import membership
index is local to destination verification and costs at most one bit per
symbol plus vector overhead.
