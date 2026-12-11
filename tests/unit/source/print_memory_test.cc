// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/source_text.h"
#include "../../../src/source/tree_structure.h"
#include "abcd/source/tree_printer.h"
#include "abcd/source/counting_sink.h"
#include <cstdlib>
#include <new>
#include <sstream>
#include <source_location>
#include <iostream>
using namespace abcd;using namespace abcd::source;
namespace {
void Check(bool ok,std::source_location at=std::source_location::current()){if(!ok){std::cerr<<at.line()<<'\n';std::abort();}}
FunctionTree Tree(std::size_t n) {
 FunctionTree t{};t.method={123};t.owner={7};t.callable=CallableKind::kFunction;t.strictness=Strictness::kStrict;
 t.parameter_scope={0};t.body_scope={1};t.body={0};t.scopes={{ScopeKind::kParameters,{}},{ScopeKind::kFunctionBody,ScopeId{0}}};
 t.origins={EntryOrigin{}};t.statements.push_back({BlockStmt{{1},0,static_cast<std::uint32_t>(n)},{0}});
 for(std::size_t i=0;i<n;++i){t.children.push_back({static_cast<std::uint32_t>(i+1)});t.statements.push_back({DebuggerStmt{},{0}});}return t;
}
}
int main(){
 // Cross both former direct-print thresholds. Transfer the backing allocation
 // without truncating embedded zeroes or copying the payload for the writer.
 {
   std::ostringstream out;
   const std::string chunk(65537, '\0');
   for(int i=0;i<17;++i) out << chunk << 'x';
   const auto size=out.view().size();
   const auto* data=out.view().data();
   SourceText text(std::move(out).str());
   Check(text.size()==size && text.AllocatedBytes()>=size && text.data()==data);
   for(int i=0;i<17;++i) Check(text.View()[(i+1)*(chunk.size()+1)-1]=='x');
 }
 for(std::size_t n:{200,201,400,800}) {
  auto tree=Tree(n);
  // Spare capacity in a caller-owned tree cannot change verifier scratch.
  const auto owned=std::get<TreeStructure>(VerifyTreeStructure(tree));
  tree.expressions.reserve(tree.expressions.capacity()+n);
  Check(std::get<TreeStructure>(VerifyTreeStructure(tree,{owned.allocated_bytes})).allocated_bytes==owned.allocated_bytes);
  CountingSink counter;std::ostream counted(&counter);
  auto first=PrintFunctionTree(tree,counted);Check(std::holds_alternative<PrintedFunction>(first));
  const auto facts=std::get<PrintedFunction>(std::move(first));
  std::ostringstream expected;Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,expected)));
  const auto bytes=counter.Bytes();Check(bytes==expected.str().size());
  std::ostringstream output;
  Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree,output)));
  SourceText text(std::move(output).str());
  const auto capacity=text.AllocatedBytes();
  SourceText transferred=std::move(text);
  Check(transferred.View()==expected.str() && transferred.AllocatedBytes()==capacity && capacity>=bytes);
  for(const auto short_work:{false,true}) {
   CountingSink sink;std::ostream output(&sink);
   auto denied=PrintFunctionTree(tree,output,{short_work?bytes:bytes-1},{facts.allocated_bytes,short_work?facts.work-1:facts.work});
   Check(std::get<TreePrintFailure>(denied).kind==(short_work?TreePrintError::kWorkLimit:TreePrintError::kOutputLimit));
  }
  std::cout<<n<<" counted "<<bytes<<" scratch "<<facts.allocated_bytes<<" work "<<facts.work<<'\n';
 }
}
