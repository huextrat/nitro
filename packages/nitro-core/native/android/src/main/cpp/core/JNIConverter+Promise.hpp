#pragma once

#include "JNIConverter.hpp"
#include "JTypedPromise.hpp"
#include "JUnit.hpp"
#include <NitroModules/Promise.hpp>

namespace margelo::nitro {

template <typename CppResult, typename JavaResult>
struct JNIConverter<Promise<CppResult>, jni::local_ref<JTypedPromise<JavaResult>>> {
  using JavaPromise = JTypedPromise<JavaResult>;

  static jni::local_ref<JavaPromise> toJNI(const Promise<CppResult>& value) {
    auto promise = JavaPromise::create();
    // The native Promise's listeners own this, and the JS engine may destroy them on any thread.
    auto owner = makeSharedGlobalRef(jni::make_global(promise));
    if constexpr (std::is_void_v<CppResult>) {
      static_assert(std::is_void_v<JavaResult>);
      value.addOnResolvedListener([owner] { JPromise::resolve(*owner, JUnit::instance()); });
    } else {
      value.addOnResolvedListener([owner](const CppResult& result) {
        try {
          JavaResult converted = JNIConverter<CppResult, JavaResult>::toJNI(result);
          JPromise::resolve(*owner, converted);
        } catch (...) {
          JPromise::reject(*owner, std::current_exception());
        }
      });
    }
    // Destroying the pending native Promise, e.g. on the JS engine's GC thread, rejects it.
    value.addOnRejectedListener([owner](const std::exception_ptr& error) { runAttached([&] { JPromise::reject(*owner, error); }); });
    return promise;
  }

  static Promise<CppResult> fromJNI(jni::alias_ref<JavaPromise> value) {
    auto promise = Promise<CppResult>::pending();
    if constexpr (std::is_void_v<CppResult>) {
      static_assert(std::is_void_v<JavaResult>);
      JPromise::addOnResolvedListener(value, [promise](jni::alias_ref<jni::JObject>) { promise.resolve(); });
    } else {
      JPromise::addOnResolvedListener(value, [promise](jni::alias_ref<jni::JObject> result) {
        try {
          using JavaClass = typename detail::JNIPromiseResult<JavaResult>::JavaClass;
          auto typedResult = jni::static_ref_cast<JavaClass>(result);
          CppResult converted = JNIConverter<CppResult, JavaResult>::fromJNI(typedResult);
          promise.resolve(std::move(converted));
        } catch (...) {
          promise.reject(std::current_exception());
        }
      });
    }
    JPromise::addOnRejectedListener(value, [promise](const std::exception_ptr& error) { promise.reject(std::exception_ptr(error)); });
    return promise;
  }
};

} // namespace margelo::nitro
