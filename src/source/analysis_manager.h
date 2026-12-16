// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ANALYSIS_MANAGER_H_
#define ABCD_SOURCE_ANALYSIS_MANAGER_H_

#include <optional>
#include <type_traits>
#include <utility>

namespace abcd::source::detail {
template<class... T>
struct Analyses {
  template<class A> static constexpr bool contains = (std::is_same_v<A,T> || ...);
};

// Registration order is construction order for dependencies. Every edge must
// point backwards, so missing dependencies, duplicates and cycles are ill-formed.
template<class... Earlier>
consteval bool ValidOrder(Analyses<Earlier...>, Analyses<>) { return true; }

template<class... Earlier, class First, class... Rest>
consteval bool ValidOrder(Analyses<Earlier...>, Analyses<First,Rest...>) {
  return !Analyses<Earlier...>::template contains<First> &&
      []<class... D>(Analyses<D...>) {
        return (Analyses<Earlier...>::template contains<D> && ...);
      }(typename First::Requires{}) &&
      ValidOrder(Analyses<Earlier...,First>{}, Analyses<Rest...>{});
}

template<class Input, class... A> class AnalysisManager;

// A builder receives only its declared dependencies. Even requesting a
// consumer need not construct a dependency if its fast path can skip it.
template<class A>
class Request final {
 public:
  Request(const Request&) = delete;
  Request& operator=(const Request&) = delete;
  const typename A::Result& Get() const { return load_(owner_); }

 private:
  template<class, class...> friend class AnalysisManager;
  template<class Owner>
  explicit Request(Owner& owner) : owner_(&owner), load_([](void* p) -> const typename A::Result& {
    return static_cast<Owner*>(p)->template Get<A>();
  }) {}
  void* owner_;
  const typename A::Result& (*load_)(void*);
};

template<class A> struct Slot { std::optional<typename A::Result> value; };

// Private bases are destroyed in reverse registration order. Only the typed
// facade can expose queries. Builders cannot call back into the manager.
// Errors unwind the attempt; emplacement never publishes a partial result.
template<class Input, class... A>
class AnalysisManager : private Slot<A>... {
  static_assert(ValidOrder(Analyses<>{}, Analyses<A...>{}));
  template<class> friend class Request;
  const Input& input_;

  template<class T, class... D>
  void Build(Analyses<D...>) {
    Slot<T>::value.emplace(T::Build(input_, Request<D>(*this)...));
  }

 protected:
  explicit AnalysisManager(const Input& input) : input_(input) {}
  AnalysisManager(Input&&) = delete;
  AnalysisManager(const Input&&) = delete;
  AnalysisManager(const AnalysisManager&) = delete;
  AnalysisManager& operator=(const AnalysisManager&) = delete;

  template<class T> bool Ready() const { return Slot<T>::value.has_value(); }
  template<class T> const typename T::Result& Get() & {
    if (!Ready<T>()) Build<T>(typename T::Requires{});
    return *Slot<T>::value;
  }
  // Only for transient inputs whose consumers have published owning results.
  template<class T> void Release() { Slot<T>::value.reset(); }
};
}  // namespace abcd::source::detail
#endif
