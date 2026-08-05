// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "HdxWiegand"

#include <jni.h>

#include <android/log.h>
#include <linux/wiegand.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <new>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

constexpr const char* kDevicePath = "/dev/wiegand";
constexpr const char* kNativeClassName = "hdx/wiegand/WiegandNative";
constexpr const char* kEventClassName = "hdx/wiegand/WiegandEvent";
constexpr const char* kEventConstructorSignature = "(IJJJJI)V";

static_assert(sizeof(wiegand_event) == WIEGAND_EVENT_SIZE);
static_assert(offsetof(wiegand_event, timestamp_ns) == 0);
static_assert(offsetof(wiegand_event, raw) == 8);
static_assert(offsetof(wiegand_event, data) == 16);
static_assert(offsetof(wiegand_event, sequence) == 24);
static_assert(offsetof(wiegand_event, bits) == 28);
static_assert(offsetof(wiegand_event, flags) == 29);
static_assert(offsetof(wiegand_event, reserved) == 30);

struct WiegandHandle {
	int deviceFd = -1;
	int stopFd = -1;
	std::atomic<bool> stopRequested{false};
};

jclass gEventClass;
jmethodID gEventConstructor;

void throwException(JNIEnv* env, const char* className, const char* message) {
	jclass exceptionClass = env->FindClass(className);
	if (exceptionClass == nullptr) {
		return;
	}
	env->ThrowNew(exceptionClass, message);
	env->DeleteLocalRef(exceptionClass);
}

void throwIOException(JNIEnv* env, const char* operation, int errorNumber) {
	char message[256];

	std::snprintf(message, sizeof(message), "%s failed: %s (%d)", operation,
		      std::strerror(errorNumber), errorNumber);
	throwException(env, "java/io/IOException", message);
}

void throwIOException(JNIEnv* env, const char* message) {
	throwException(env, "java/io/IOException", message);
}

WiegandHandle* getHandle(JNIEnv* env, jlong nativeHandle) {
	if (nativeHandle == 0) {
		throwException(env, "java/lang/IllegalStateException",
			       "Wiegand handle is closed");
		return nullptr;
	}

	return reinterpret_cast<WiegandHandle*>(
		static_cast<uintptr_t>(nativeHandle));
}

void closeFd(int* fd) {
	if (*fd < 0) {
		return;
	}
	if (close(*fd) < 0) {
		LOGE("close(%d) failed: %s", *fd, std::strerror(errno));
	}
	*fd = -1;
}

void drainStopFd(int fd) {
	uint64_t value;
	ssize_t result;

	do {
		result = read(fd, &value, sizeof(value));
	} while (result < 0 && errno == EINTR);
}

jlong JNICALL nativeOpen(JNIEnv* env, jclass clazz) {
	(void)clazz;

	int deviceFd;
	do {
		deviceFd = open(kDevicePath, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	} while (deviceFd < 0 && errno == EINTR);
	if (deviceFd < 0) {
		throwIOException(env, "open(/dev/wiegand)", errno);
		return 0;
	}

	int stopFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (stopFd < 0) {
		int savedErrno = errno;
		close(deviceFd);
		throwIOException(env, "eventfd", savedErrno);
		return 0;
	}

	auto* handle = new (std::nothrow) WiegandHandle();
	if (handle == nullptr) {
		close(stopFd);
		close(deviceFd);
		throwException(env, "java/lang/OutOfMemoryError",
			       "Unable to allocate Wiegand handle");
		return 0;
	}

	handle->deviceFd = deviceFd;
	handle->stopFd = stopFd;
	LOGI("opened %s: deviceFd=%d stopFd=%d", kDevicePath, deviceFd, stopFd);

	return static_cast<jlong>(reinterpret_cast<uintptr_t>(handle));
}

jobject JNICALL nativeWaitEvent(JNIEnv* env, jclass clazz, jlong nativeHandle) {
	(void)clazz;

	WiegandHandle* handle = getHandle(env, nativeHandle);
	if (handle == nullptr) {
		return nullptr;
	}

	for (;;) {
		if (handle->stopRequested.load(std::memory_order_acquire)) {
			return nullptr;
		}

		pollfd fds[2] = {
			{handle->deviceFd, POLLIN, 0},
			{handle->stopFd, POLLIN, 0},
		};

		int pollResult;
		do {
			pollResult = poll(fds, 2, -1);
		} while (pollResult < 0 && errno == EINTR);
		if (pollResult < 0) {
			throwIOException(env, "poll", errno);
			return nullptr;
		}

		if (handle->stopRequested.load(std::memory_order_acquire) ||
		    (fds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
			if (fds[1].revents & POLLIN) {
				drainStopFd(handle->stopFd);
			}
			return nullptr;
		}

		if (fds[0].revents & POLLIN) {
			wiegand_event event{};
			ssize_t readResult;

			do {
				readResult = read(handle->deviceFd, &event, sizeof(event));
			} while (readResult < 0 && errno == EINTR);

			if (readResult < 0 && errno == EAGAIN) {
				continue;
			}
			if (readResult < 0) {
				throwIOException(env, "read(/dev/wiegand)", errno);
				return nullptr;
			}
			if (readResult != static_cast<ssize_t>(sizeof(event))) {
				throwIOException(env,
						 "Short read from /dev/wiegand ABI");
				return nullptr;
			}
			if ((event.bits != 26 && event.bits != 34) ||
			    event.reserved != 0) {
				throwIOException(env,
						 "Invalid /dev/wiegand event ABI");
				return nullptr;
			}

			return env->NewObject(
				gEventClass, gEventConstructor,
				static_cast<jint>(event.bits),
				static_cast<jlong>(event.data),
				static_cast<jlong>(event.raw),
				static_cast<jlong>(event.sequence),
				static_cast<jlong>(event.timestamp_ns),
				static_cast<jint>(event.flags));
		}

		if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			throwIOException(env, "/dev/wiegand poll error");
			return nullptr;
		}
	}
}

void JNICALL nativeStop(JNIEnv* env, jclass clazz, jlong nativeHandle) {
	(void)clazz;

	WiegandHandle* handle = getHandle(env, nativeHandle);
	if (handle == nullptr) {
		return;
	}
	if (handle->stopRequested.exchange(true, std::memory_order_acq_rel)) {
		return;
	}

	uint64_t value = 1;
	ssize_t result;
	do {
		result = write(handle->stopFd, &value, sizeof(value));
	} while (result < 0 && errno == EINTR);
	if (result < 0 && errno != EAGAIN) {
		throwIOException(env, "eventfd write", errno);
	}
}

void JNICALL nativeClose(JNIEnv* env, jclass clazz, jlong nativeHandle) {
	(void)clazz;

	WiegandHandle* handle = getHandle(env, nativeHandle);
	if (handle == nullptr) {
		return;
	}

	closeFd(&handle->stopFd);
	closeFd(&handle->deviceFd);
	delete handle;
}

const JNINativeMethod kMethods[] = {
	{const_cast<char*>("nativeOpen"), const_cast<char*>("()J"),
	 reinterpret_cast<void*>(nativeOpen)},
	{const_cast<char*>("nativeWaitEvent"),
	 const_cast<char*>("(J)Lhdx/wiegand/WiegandEvent;"),
	 reinterpret_cast<void*>(nativeWaitEvent)},
	{const_cast<char*>("nativeStop"), const_cast<char*>("(J)V"),
	 reinterpret_cast<void*>(nativeStop)},
	{const_cast<char*>("nativeClose"), const_cast<char*>("(J)V"),
	 reinterpret_cast<void*>(nativeClose)},
};

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
	(void)reserved;

	JNIEnv* env;
	if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
		return JNI_ERR;
	}

	jclass nativeClass = env->FindClass(kNativeClassName);
	if (nativeClass == nullptr) {
		return JNI_ERR;
	}

	jclass eventClass = env->FindClass(kEventClassName);
	if (eventClass == nullptr) {
		env->DeleteLocalRef(nativeClass);
		return JNI_ERR;
	}

	gEventClass = static_cast<jclass>(env->NewGlobalRef(eventClass));
	env->DeleteLocalRef(eventClass);
	if (gEventClass == nullptr) {
		env->DeleteLocalRef(nativeClass);
		return JNI_ERR;
	}

	gEventConstructor = env->GetMethodID(
		gEventClass, "<init>", kEventConstructorSignature);
	if (gEventConstructor == nullptr ||
	    env->RegisterNatives(nativeClass, kMethods,
				 static_cast<jint>(sizeof(kMethods) /
						   sizeof(kMethods[0]))) != JNI_OK) {
		env->DeleteGlobalRef(gEventClass);
		gEventClass = nullptr;
		env->DeleteLocalRef(nativeClass);
		return JNI_ERR;
	}

	env->DeleteLocalRef(nativeClass);
	return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL JNI_OnUnload(JavaVM* vm, void* reserved) {
	(void)reserved;

	JNIEnv* env;
	if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
		return;
	}
	if (gEventClass != nullptr) {
		env->DeleteGlobalRef(gEventClass);
		gEventClass = nullptr;
	}
	gEventConstructor = nullptr;
}
