// Generated table. Do not edit.
#pragma once
#include "core/vr/solid_weapon.h"
#include <span>
namespace VR::LeftClash {
inline constexpr Solid::Capsule Caps_60[] = {
    {{3.64470303e-08f, 0.0401265689f, 0.040778309f}, {6.34448369e-08f, 0.0461605214f, -0.526817538f}, 0.02f},
    {{0.0f, -0.0431243058f, -0.369861259f}, {3.64470303e-08f, 0.0401265689f, 0.040778309f}, 0.03f},
};
inline constexpr Solid::Capsule Caps_61[] = {
    {{3.64470303e-08f, 0.0485736914f, -0.109022282f}, {6.34448512e-08f, 0.0234058369f, -0.952807307f}, 0.02f},
    {{0.0f, -0.0829036681f, -0.096735371f}, {0.0f, -0.09803414f, -0.423123208f}, 0.03f},
};
inline constexpr Solid::Capsule Caps_140[] = {
    {{2.84614607e-08f, 0.0388106747f, -0.0421898788f}, {5.0598139e-08f, 0.0415523709f, -0.451134824f}, 0.02f},
};
inline constexpr Solid::Capsule Caps_141[] = {
    {{2.84614554e-08f, 0.0306410166f, -0.0659774697f}, {5.05981177e-08f, 0.0311367754f, -0.595810354f}, 0.02f},
};
inline constexpr Solid::Capsule Caps_142[] = {
    {{2.84614607e-08f, 0.0312912678f, -0.0586333704f}, {0.00638888975f, 0.0197599227f, -0.36886011f}, 0.02f},
};
inline constexpr Solid::Capsule Caps_150[] = {
    {{4.47034836e-08f, -0.140655188f, 0.0571754082f}, {3.15601589e-08f, -0.136465812f, -0.554210377f}, 0.07f},
};
inline constexpr Solid::Capsule Caps_180[] = {
    {{3.64378181e-08f, 0.207780765f, -0.360269395f}, {3.63631791e-08f, 0.205314708f, -0.189684353f}, 0.025f},
};
inline constexpr Solid::Capsule Caps_181[] = {
    {{3.64378181e-08f, 0.210821911f, -0.368992316f}, {3.63631791e-08f, 0.207299464f, -0.199451488f}, 0.025f},
};
inline constexpr Solid::Capsule Caps_190[] = {
    {{-0.164754127f, 0.342985517f, -0.094796137f}, {-0.149512137f, -0.357910337f, -0.0909088416f}, 0.0586304314f},
    {{-0.0597098199f, 0.343341387f, -0.0932642978f}, {-0.0386207676f, -0.343793411f, -0.0900863269f}, 0.0586304314f},
    {{0.0453475499f, 0.343701087f, -0.0917338338f}, {0.0722575393f, -0.329680316f, -0.089262437f}, 0.0586304314f},
    {{0.150418588f, 0.34406502f, -0.0902048104f}, {0.183122178f, -0.315571453f, -0.0884371065f}, 0.0586304314f},
};
inline constexpr Solid::Capsule Caps_191[] = {
    {{-0.253172136f, 0.00711337978f, -0.0744306949f}, {-0.233012099f, -0.339726689f, -0.073965899f}, 0.0548512351f},
    {{-0.150439574f, 0.059682062f, -0.0708847071f}, {-0.137599835f, -0.313413578f, -0.0709066111f}, 0.0548512351f},
    {{-0.0476085411f, 0.112273483f, -0.0673328625f}, {-0.0422860416f, -0.287123205f, -0.0678531799f}, 0.0548512351f},
    {{0.0553066846f, 0.164881442f, -0.0637760166f}, {0.0529435589f, -0.26084937f, -0.0648047502f}, 0.0548512351f},
};
inline constexpr Solid::Capsule Caps_200[] = {
    {{0.0f, 0.14f, -0.018f}, {0.0f, -0.706f, -0.018f}, 0.03f},
};
inline constexpr Solid::Capsule Caps_201[] = {
    {{0.0f, 0.142347927f, -0.00771511414f}, {0.0f, -0.706f, -0.018f}, 0.0275f},
};
inline constexpr Solid::Capsule Caps_330[] = {
    {{4.34173231e-08f, -0.183383015f, -0.131995179f}, {-0.00125987624f, -0.183611408f, -0.631934463f}, 0.055f},
};
inline constexpr Solid::Capsule Caps_350[] = {
    {{3.64470374e-08f, -0.106907764f, 0.337936658f}, {6.34448298e-08f, -0.315554383f, -0.548318855f}, 0.0625f},
};
inline constexpr Solid::Capsule Caps_360[] = {
    {{3.64470374e-08f, 0.0285932459f, 0.0817227235f}, {6.3444844e-08f, 0.0302590802f, -1.0842973f}, 0.02f},
};
inline std::span<const Solid::Capsule> Find(int family) {
    switch (family) {
    case 60: return Caps_60;
    case 61: return Caps_61;
    case 140: return Caps_140;
    case 141: return Caps_141;
    case 142: return Caps_142;
    case 150: return Caps_150;
    case 180: return Caps_180;
    case 181: return Caps_181;
    case 190: return Caps_190;
    case 191: return Caps_191;
    case 200: return Caps_200;
    case 201: return Caps_201;
    case 330: return Caps_330;
    case 350: return Caps_350;
    case 360: return Caps_360;
    default: return {};
    }
}
} // namespace VR::LeftClash
