// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_PRINT_TRACE_H_
#define ABCD_SOURCE_TREE_PRINT_TRACE_H_
#include "abcd/source/tree_print_failure.h"
#include <exception>
#include <algorithm>
namespace abcd::source {
// Synchronous diagnostic scope, isolated per thread and nested invocation.
class TreePrintTrace {
 public:
  explicit TreePrintTrace(bool inherit=false) : previous_(active_) {
    if(inherit && previous_) {
      failure=previous_->failure;failure.obligation.reset();failure.cause={};
    }
    active_=this;
  }
  ~TreePrintTrace() { active_=previous_; }
  TreePrintTrace(const TreePrintTrace&)=delete;
  static TreePrintTrace* Active() { return active_; }
  void Propagate() const {if(previous_ && failure.obligation)previous_->failure=failure;}
  TreePrintFailure Capture(TreePrintError kind) const { auto f=failure;f.kind=kind;return f; }
  TreePrintFailure failure{TreePrintError::kResourceLimit};
 private:
  inline static thread_local TreePrintTrace* active_=nullptr;
  TreePrintTrace* previous_;
};
inline void PrintObligation(TreeObligation obligation, const TreeLocation& location,
    std::optional<FunctionOwnerId> owner = {}) {
  if (auto* trace = TreePrintTrace::Active()) {
    trace->failure.obligation = obligation;
    trace->failure.location = location;
    if (owner) trace->failure.owner = owner;
  }
}
class TreePrintLocationScope {
 public:
  template<class Tree> explicit TreePrintLocationScope(const Tree& tree):trace_(TreePrintTrace::Active()) {
    if(trace_){old_=trace_->failure.location;owner_=trace_->failure.owner;trace_->failure.location={};
      trace_->failure.location.method=tree.method;trace_->failure.owner=tree.owner;}
  }
  ~TreePrintLocationScope(){if(trace_&&std::uncaught_exceptions()==exceptions_){trace_->failure.location=old_;trace_->failure.owner=owner_;}}
 private:
  int exceptions_=std::uncaught_exceptions();
  TreePrintTrace* trace_;TreeLocation old_;std::optional<FunctionOwnerId> owner_;
};
class TreePrintSiteScope {
 public:
  explicit TreePrintSiteScope(TreePrintSite site):trace_(TreePrintTrace::Active()) {
    if(trace_){old_=trace_->failure.site;trace_->failure.site=site;}
  }
  ~TreePrintSiteScope(){if(trace_ && std::uncaught_exceptions()==exceptions_)trace_->failure.site=old_;}
 private:
  int exceptions_=std::uncaught_exceptions();
  TreePrintTrace* trace_;TreePrintSite old_=TreePrintSite::kPublication;
};
}
#endif
