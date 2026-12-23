/*
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "CancellationSignal.h"

#include <utility>

namespace aidl::android::hardware::biometrics::fingerprint {

CancellationSignal::CancellationSignal(std::weak_ptr<Session> session, uint64_t opGen)
    : mSession(std::move(session)), mOpGen(opGen) {}

ndk::ScopedAStatus CancellationSignal::cancel() {
    auto session = mSession.lock();
    if (!session) {
        return ndk::ScopedAStatus::ok();
    }
    return session->cancel(mOpGen);
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
