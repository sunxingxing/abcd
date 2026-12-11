// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "ecmascript/napi/include/jsnapi.h"

#include <iostream>

namespace {
bool Observe(panda::ecmascript::EcmaVM* vm, int argc, char** argv) {
  panda::LocalScope scope(vm);
  const auto global = panda::JSNApi::GetGlobalObject(vm);
  if (argc >= 4) {
    panda::JSNApi::SetBundle(vm, false);
    if (!panda::JSNApi::Execute(vm, argv[2], argv[3])) {
      std::cerr << "Could not execute the selected module record\n";
      return false;
    }
    const auto exported = panda::JSNApi::GetExportObjectFromBuffer(vm, argv[3], argc == 5 ? argv[4] : "default");
    if (exported.IsEmpty() || !exported->IsFunction(vm) ||
        !global->Set(vm, panda::StringRef::NewFromUtf8(vm, "abcdOracleConstructor"), exported)) {
      std::cerr << "The selected module export is not a function\n";
      return false;
    }
    panda::JSNApi::SetBundle(vm, true);
  }
  if (!panda::JSNApi::Execute(vm, argv[1], "func_main_0")) {
    std::cerr << "Could not execute the oracle script\n";
    return false;
  }
  const auto result = global->Get(vm, panda::StringRef::NewFromUtf8(vm, "abcdOracleTrace"));
  if (result.IsEmpty() || !result->IsString(vm)) {
    std::cerr << "The oracle script did not publish a trace\n";
    return false;
  }
  std::cout << "ABCD-ARK-TRACE " << result->ToString(vm)->ToString(vm) << '\n';
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 2 && argc != 4 && argc != 5) {
    std::cerr << "usage: ark_previewer_oracle TRACE.abc [MODULE.abc RECORD [EXPORT]]\n";
    return 1;
  }
  panda::RuntimeOption option;
  option.SetEnableAsmInterpreter(false);
  auto* vm = panda::JSNApi::CreateJSVM(option);
  if (!vm) {
    std::cerr << "Could not initialize the Ark previewer VM\n";
    return 1;
  }
  const bool observed = Observe(vm, argc, argv);
  panda::JSNApi::DestroyJSVM(vm);
  return observed ? 0 : 1;
}
