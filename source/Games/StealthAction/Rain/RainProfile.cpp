#include "RainProfile.h"

#include <cmath>
#include <algorithm>
#include <array>
#include <type_traits>
#include <variant>

namespace
{
    enum class Blend
    {
        Linear,
        Angle,    // degrees, the short way round
        Switch    // cannot blend; text, flags and whole numbers always switch
    };

    // One value of the profile: its key in the string, its member, and the limits of a number. The limits keep any
    // input from hanging the game or breaking its maths, and are at least as wide as the menu's sliders.
    struct Value
    {
        const char* key;
        std::variant<float RainProfile::*, int RainProfile::*, bool RainProfile::*, std::string RainProfile::*> member;
        double lo = 0.0, hi = 0.0;
        Blend blend = Blend::Linear;
    };

    // Slab heights switch because they set the drops' train spacing: blending them would make every drop race.
    const std::array<Value, 52> kValues = { {
        { "v", &RainProfile::version, 0, 1000000 },
        { "look", &RainProfile::look },
        { "i", &RainProfile::intensity, 0, 1 },
        { "wd", &RainProfile::windDir, -360, 720, Blend::Angle },
        { "ws", &RainProfile::windSpeed, 0, 40 },
        { "gu", &RainProfile::gustiness, 0, 1 },
        { "vis", &RainProfile::visibility, 0, 10 },
        { "den", &RainProfile::density, 0, 10 },
        { "exp", &RainProfile::exposure, 0, 1 },
        { "lmin", &RainProfile::lenMin, 0, 5 },
        { "lmax", &RainProfile::lenMax, 0, 10 },
        { "da", &RainProfile::dropAlpha, 0, 1 },
        { "dw", &RainProfile::dropWidth, 0, 20 },
        { "wb", &RainProfile::waterBright, 0, 4 },
        { "wr", &RainProfile::waterRim, 0, 1 },
        { "day", &RainProfile::dayStrength, 0, 2 },
        { "spd", &RainProfile::speed, 0, 5 },
        { "spl", &RainProfile::splashes },
        { "spa", &RainProfile::splashAlpha, 0, 4 },
        { "spz", &RainProfile::splashSize, 0, 10 },
        { "spb", &RainProfile::splashBright, 0, 50 },
        { "sla", &RainProfile::splatAlpha, 0, 4 },
        { "puf", &RainProfile::puffAlpha, 0, 4 },
        { "rip", &RainProfile::rippleAlpha, 0, 4 },
        { "rps", &RainProfile::rippleSize, 0, 10 },
        { "gs", &RainProfile::gSplash, -0.95, 0.95 },   // the scattering function divides by zero at 1
        { "sy", &RainProfile::groundSpray, 0, 10 },
        { "fp", &RainProfile::farSplashes, 0, 10 },
        { "nr", &RainProfile::nearRange, 0, 60 },       // the near drops' memory grows with its square
        { "msp", &RainProfile::midSplashes, 0, 2 },
        { "ca", &RainProfile::cardAlpha, 0, 4 },
        { "fa", &RainProfile::farAlpha, 0, 4 },
        { "cd", &RainProfile::closeDensity, 0, 2 },
        { "cw", &RainProfile::closeWidth, 0, 20 },
        { "ng", &RainProfile::nearGain, 0, 20 },
        { "dg", &RainProfile::distGain, 0, 20 },
        { "ds", &RainProfile::distSpeed, 0.1, 10 },
        { "hz", &RainProfile::distHaze, 0, 50 },
        { "hm", &RainProfile::hazeMotion, 0, 1 },
        { "dm", &RainProfile::distantMode, 0, 1 },
        { "la", &RainProfile::layerAlpha, 0, 4 },
        { "bd", &RainProfile::bokehDensity, 0, 10 },
        { "ba", &RainProfile::bokehAlpha, 0, 1 },
        { "su", &RainProfile::slabAbove, 1, 60, Blend::Switch },
        { "sd", &RainProfile::slabBelow, 1, 60, Blend::Switch },
        { "tt", &RainProfile::traceTop, -100, 1000, Blend::Switch },
        { "tb", &RainProfile::traceBottom, -1000, 100, Blend::Switch },
        { "ka", &RainProfile::kAmbient, 0, 10 },
        { "kb", &RainProfile::kBack, 0, 10 },
        { "kf", &RainProfile::kForward, 0, 10 },
        { "g", &RainProfile::gDrop, -0.95, 0.95 },
        { "gc", &RainProfile::glintCap, 0, 100 },
    } };

    template <typename Member>
    void Set(RainProfile& p, Member member, double v, const Value& value)
    {
        using Number = std::remove_reference_t<decltype(p.*member)>;
        p.*member = static_cast<Number>(std::clamp(v, value.lo, value.hi));
    }
}

double RainProfile::R3(double x)
{
    if (x == 0.0)
        return 0.0;
    const double m = std::floor(std::log10(std::abs(x)));
    const double s = std::pow(10.0, 2.0 - m);
    return std::round(x * s) / s;
}

nlohmann::json RainProfile::ToJson() const
{
    nlohmann::json j;
    for (const Value& value : kValues)
        std::visit([&](auto member)
        {
            if constexpr (std::is_same_v<decltype(member), float RainProfile::*>)
                j[value.key] = R3(this->*member);
            else
                j[value.key] = this->*member;
        }, value.member);
    return j;
}

bool RainProfile::FromJson(const nlohmann::json& j)
{
    if (!j.is_object())
        return false;

    // Missing keys keep the current value, wrong-typed keys are ignored.
    for (const Value& value : kValues)
    {
        const auto found = j.find(value.key);
        if (found == j.end())
            continue;
        std::visit([&](auto member)
        {
            using Member = decltype(member);
            if constexpr (std::is_same_v<Member, std::string RainProfile::*>)
            {
                if (found->is_string())
                    this->*member = found->template get<std::string>();
            }
            else if constexpr (std::is_same_v<Member, bool RainProfile::*>)
            {
                if (found->is_boolean())
                    this->*member = found->template get<bool>();
            }
            else
            {
                const bool typed = std::is_same_v<Member, int RainProfile::*> ? found->is_number_integer() : found->is_number();
                // Clamped as a double: out of the member's range the conversion itself is undefined.
                if (typed)
                    Set(*this, member, found->template get<double>(), value);
            }
        }, value.member);
    }
    Clamp();
    return true;
}

void RainProfile::Clamp()
{
    const RainProfile defaults;
    for (const Value& value : kValues)
        std::visit([&](auto member)
        {
            using Member = decltype(member);
            if constexpr (std::is_same_v<Member, float RainProfile::*> || std::is_same_v<Member, int RainProfile::*>)
            {
                const double v = static_cast<double>(this->*member);
                Set(*this, member, std::isfinite(v) ? v : static_cast<double>(defaults.*member), value);
            }
        }, value.member);

    // Pairs that are only usable in order: a length range, and a trace from above to below.
    lenMax = std::max(lenMax, lenMin);
    traceTop = std::max(traceTop, traceBottom + 1.0f);
}

std::string RainProfile::ToProfileString() const
{
    std::string s = ToJson().dump();
    std::replace(s.begin(), s.end(), '"', '\'');
    return s;
}

bool RainProfile::FromProfileString(const std::string& s, RainProfile& out)
{
    std::string text = s;
    std::replace(text.begin(), text.end(), '\'', '"');

    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return false;

    out = RainProfile();
    out.FromJson(j);
    return true;
}

const char* RainProfile::PresetNames[5] = { "drizzle", "light", "moderate", "heavy", "storm" };

RainProfile RainProfile::Preset(const std::string& name)
{
    RainProfile p;
    if (name == "drizzle")
    {
        p.intensity = 0.15f; p.windSpeed = 1.5f; p.gustiness = 0.2f; p.look = "fine"; p.exposure = 0.09f;
        p.visibility = 0.5f; p.closeDensity = 0.5f; p.closeWidth = 1.8f; p.nearGain = 1.0f; p.distHaze = 6.9f;
    }
    else if (name == "light")
    {
        p.intensity = 0.35f; p.windSpeed = 2.0f; p.gustiness = 0.25f; p.look = "fine"; p.visibility = 0.42f;
        p.closeDensity = 1.0f; p.closeWidth = 2.8f; p.nearGain = 1.2f; p.distHaze = 11.1f;
    }
    else if (name == "moderate")
    {
        p.intensity = 0.55f; p.windSpeed = 3.0f; p.gustiness = 0.3f; p.look = "spray"; p.closeWidth = 3.2f;
    }
    else if (name == "heavy")
    {
        p.intensity = 0.8f; p.windSpeed = 3.0f; p.gustiness = 0.35f; p.look = "heavy";
    }
    else if (name == "storm")
    {
        p.intensity = 1.0f; p.windSpeed = 8.0f; p.gustiness = 0.6f; p.look = "heavy";
    }
    return p;
}

std::string RainProfile::LookOrDefault() const
{
    if (look == "heavy" || look == "fine" || look == "spray")
        return look;
    return "heavy";
}

void RainTransition::Start(RainProfile& current, RainProfile target, float seconds, std::initializer_list<std::string_view> keys)
{
    target.Clamp();
    changes.resize(kValues.size());
    // From calm there is no direction to turn from.
    const bool calm = current.windSpeed <= 0.0f;
    for (size_t i = 0; i < kValues.size(); ++i)
    {
        const Value& value = kValues[i];
        if (keys.size() != 0 && std::find(keys.begin(), keys.end(), value.key) == keys.end())
            continue;
        std::visit([&](auto member)
        {
            from.*member = current.*member;
            to.*member = target.*member;
        }, value.member);
        const bool atOnce = !(seconds > 0.0f) || (calm && value.blend == Blend::Angle);
        changes[i] = Change{ atOnce ? 0.0f : seconds, 0.0f };
        if (atOnce)
            std::visit([&](auto member) { current.*member = to.*member; }, value.member);
    }
}

void RainTransition::Advance(RainProfile& current, float dt)
{
    for (size_t i = 0; i < changes.size(); ++i)
    {
        Change& change = changes[i];
        if (change.seconds <= 0.0f)
            continue;
        change.elapsed += dt;
        const float share = std::min(1.0f, change.elapsed / change.seconds);
        const Value& value = kValues[i];
        std::visit([&](auto member)
        {
            if constexpr (std::is_same_v<decltype(member), float RainProfile::*>)
            {
                if (value.blend != Blend::Switch)
                {
                    float step = to.*member - from.*member;
                    if (value.blend == Blend::Angle)
                        step = std::remainder(step, 360.0f);
                    const float eased = share * share * (3.0f - 2.0f * share);
                    current.*member = share < 1.0f ? from.*member + step * eased : to.*member;
                    return;
                }
            }
            if (share >= 0.5f)
            {
                current.*member = to.*member;
                change.seconds = 0.0f;
            }
        }, value.member);
        if (share >= 1.0f)
            change.seconds = 0.0f;
    }
}

void RainTransition::Cancel()
{
    changes.clear();
}
