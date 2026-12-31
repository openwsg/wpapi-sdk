#pragma once
inline int projectDelay(const SfParams& params) noexcept {
    return params.values[0]>=3000 ? 1024 : 0;
}
