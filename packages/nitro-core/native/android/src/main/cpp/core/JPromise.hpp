//
//  JPromise.hpp
//  react-native-nitro
//
//  Created by Marc Rousavy on 14.07.24.
//

#pragma once

#include "JNIConverter+Error.hpp"
#include <NitroModules/NitroLogger.hpp>
#include <cassert>
#include <exception>
#include <fbjni/fbjni.h>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace margelo::nitro {

namespace jni = facebook::jni;

struct JOnResolvedCallback : public jni::JavaClass<JOnResolvedCallback> {
  static constexpr auto kJavaDescriptor = "Lcom/margelo/nitro/core/Promise$OnResolvedCallback;";
  void onResolved(const jni::alias_ref<jni::JObject>& result) const {
    static const auto method = javaClassLocal()->getMethod<void(jni::alias_ref<jni::JObject>)>("onResolved");
    method(self(), result);
  }
};

struct JOnRejectedCallback : public jni::JavaClass<JOnRejectedCallback> {
  static constexpr auto kJavaDescriptor = "Lcom/margelo/nitro/core/Promise$OnRejectedCallback;";
  void onRejected(const jni::alias_ref<jni::JThrowable>& error) const {
    static const auto method = javaClassLocal()->getMethod<void(jni::alias_ref<jni::JThrowable>)>("onRejected");
    method(self(), error);
  }
};

/**
 * JNI state of a Kotlin `Promise`.
 *
 * The settled value lives in the Kotlin object (`mResult` / `mError`), so the JVM's GC owns it. This class only keeps the
 * settlement state and the pending listeners. A settled Promise therefore holds no JNI global reference. ART's GC does
 * not run because its global reference table fills up, so retaining one per settled Promise until the Kotlin object is
 * collected aborts the process once ~51,200 Promises settle between two collections.
 *
 * Resolved listeners borrow the result while they run. Listeners added after settlement read it back from the Kotlin
 * object, which is why the listener functions take that object.
 *
 * Calls and destruction require an attached calling thread.
 */
class JPromise final : public jni::HybridClass<JPromise> {
public:
  static constexpr auto kJavaDescriptor = "Lcom/margelo/nitro/core/Promise;";
  using OnResolvedFunc = std::function<void(jni::alias_ref<jni::JObject>)>;
  using OnRejectedFunc = std::function<void(const std::exception_ptr&)>;

private:
  using ErrorConverter = JNIConverter<std::exception_ptr, jni::local_ref<jni::JThrowable>>;
  enum class State { Pending, Resolved, Rejected };

  /**
   * Create a new, still unresolved `JPromise` from Java.
   */
  static jni::local_ref<JPromise::jhybriddata> initHybrid(jni::alias_ref<jhybridobject>) {
    return makeCxxInstance();
  }

public:
  /**
   * Create a new, still unresolved `JPromise` from C++.
   */
  static jni::local_ref<JPromise::javaobject> create() {
    return newObjectCxxArgs();
  }

public:
  static void resolve(jni::alias_ref<javaobject> self, jni::alias_ref<jni::JObject> result) {
    static const auto resultField = javaClassStatic()->getField<jobject>("mResult");
    auto* promise = self->cthis();
    std::unique_lock lock(promise->_mutex);
    assert(promise->_state == State::Pending && "Promise<T> cannot be resolved/rejected twice!");
    self->setFieldValue(resultField, result.get());
    promise->_state = State::Resolved;
    auto listeners = std::move(promise->_onResolvedListeners);
    auto dropped = std::move(promise->_onRejectedListeners);

    lock.unlock();
    for (const auto& listener : listeners) {
      listener(result);
    }
  }
  static void reject(jni::alias_ref<javaobject> self, jni::alias_ref<jni::JThrowable> error) {
    settleRejected(self, error, ErrorConverter::fromJNI(error));
  }
  static void reject(jni::alias_ref<javaobject> self, const std::exception_ptr& error) {
    auto throwable = ErrorConverter::toJNI(error);
    settleRejected(self, throwable, error);
  }

public:
  /** Calls `onResolved` with the result once `self` resolves, or now if it already did. Dropped if it rejects. */
  static void addOnResolvedListener(jni::alias_ref<javaobject> self, OnResolvedFunc&& onResolved) {
    static const auto resultField = javaClassStatic()->getField<jobject>("mResult");
    auto* promise = self->cthis();
    std::unique_lock lock(promise->_mutex);
    switch (promise->_state) {
      case State::Pending:
        promise->_onResolvedListeners.push_back(std::move(onResolved));
        break;
      case State::Resolved: {
        auto result = self->getFieldValue(resultField);
        lock.unlock();
        onResolved(result);
        break;
      }
      case State::Rejected:
        break;
    }
  }
  /** Calls `onRejected` with the error once `self` rejects, or now if it already did. Dropped if it resolves. */
  static void addOnRejectedListener(jni::alias_ref<javaobject> self, OnRejectedFunc&& onRejected) {
    static const auto errorField = javaClassStatic()->getField<jthrowable>("mError");
    auto* promise = self->cthis();
    std::unique_lock lock(promise->_mutex);
    switch (promise->_state) {
      case State::Pending:
        promise->_onRejectedListeners.push_back(std::move(onRejected));
        break;
      case State::Rejected: {
        auto error = ErrorConverter::fromJNI(self->getFieldValue(errorField));
        lock.unlock();
        onRejected(error);
        break;
      }
      case State::Resolved:
        break;
    }
  }

private:
  static void settleRejected(jni::alias_ref<javaobject> self, jni::alias_ref<jni::JThrowable> throwable, const std::exception_ptr& error) {
    static const auto errorField = javaClassStatic()->getField<jthrowable>("mError");
    auto* promise = self->cthis();
    std::unique_lock lock(promise->_mutex);
    assert(promise->_state == State::Pending && "Promise<T> cannot be resolved/rejected twice!");
    self->setFieldValue(errorField, throwable.get());
    promise->_state = State::Rejected;
    auto listeners = std::move(promise->_onRejectedListeners);
    auto dropped = std::move(promise->_onResolvedListeners);

    lock.unlock();
    for (const auto& listener : listeners) {
      listener(error);
    }
  }

  static void rejectJava(jni::alias_ref<jhybridobject> self, jni::alias_ref<jni::JThrowable> error) {
    reject(self, error);
  }
  static void addOnResolvedListenerJava(jni::alias_ref<jhybridobject> self, jni::alias_ref<JOnResolvedCallback> callback) {
    addOnResolvedListener(self,
                          [callback = jni::make_global(callback)](jni::alias_ref<jni::JObject> result) { callback->onResolved(result); });
  }
  static void addOnRejectedListenerJava(jni::alias_ref<jhybridobject> self, jni::alias_ref<JOnRejectedCallback> callback) {
    addOnRejectedListener(self, [callback = jni::make_global(callback)](const std::exception_ptr& error) {
      callback->onRejected(ErrorConverter::toJNI(error));
    });
  }

private:
  JPromise() = default;

public:
  ~JPromise() override {
    // The Kotlin object is gone, so a Promise destroyed while pending can only reject its native listeners.
    if (_state == State::Pending) {
      Logger::log(LogLevel::Warning, "Promise", "Promise was destroyed while still pending!");
      auto error = std::make_exception_ptr(std::runtime_error("Timeouted! Promise was destroyed in native."));
      for (const auto& listener : _onRejectedListeners) {
        listener(error);
      }
    }
  }

private:
  friend HybridBase;
  using HybridBase::HybridBase;
  std::mutex _mutex;
  State _state = State::Pending;
  std::vector<OnResolvedFunc> _onResolvedListeners;
  std::vector<OnRejectedFunc> _onRejectedListeners;

public:
  static void registerNatives() {
    registerHybrid({
        makeNativeMethod("initHybrid", JPromise::initHybrid),
        makeNativeMethod("nativeResolve", JPromise::resolve),
        makeNativeMethod("nativeReject", JPromise::rejectJava),
        makeNativeMethod("addOnResolvedListener", JPromise::addOnResolvedListenerJava),
        makeNativeMethod("addOnRejectedListener", JPromise::addOnRejectedListenerJava),
    });
  }
};

} // namespace margelo::nitro
