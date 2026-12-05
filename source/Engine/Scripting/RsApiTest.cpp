// Standalone check of RsApi.h (no engine needed):  g++ -std=c++20 RsApiTest.cpp -o rsapi_test && ./rsapi_test [out.json]
#include "RsApi.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

struct Entity {
    RS_CLASS(Entity, Entity);
public:
    void Teleport(float x, float y, float z) { (void)x; (void)y; (void)z; }
    RS_METHOD(Teleport, "x, y, z", "Moves the entity");
};

class Door : public Entity {
    RS_CLASS(Door, Entity);
public:
    RS_EVENT0(OnOpened);
    RS_EVENT(OnBlocked, Entity* blocker, float force);
    RS_EVENT(OnHit, float force, int32_t count);
    void Open(float speed = 1.0f) { opened = true; OnOpened(); (void)speed; }
    RS_METHOD(Open, "speed = 1.0", "Opens the door");
    bool IsOpen() const { return opened; }
    RS_PURE_METHOD(IsOpen, "", "True while open");
    bool opened = false;
};

int32_t RandomRange(int32_t lo, int32_t hi) { return lo + (hi - lo) / 2; }
RS_PURE_FUNCTION(RandomRange, "min = 0, max = 10", "A number in a range");

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char** argv) {
    const std::string j = rs::Registry::Get().DumpApiJson();
    CHECK(j.find("\"name\":\"Door.Open\"") != std::string::npos);
    CHECK(j.find("{\"name\":\"speed\",\"type\":\"float\",\"default\":\"1.0\"}") != std::string::npos);
    CHECK(j.find("\"name\":\"Door.IsOpen\"") != std::string::npos);
    CHECK(j.find("\"ret\":\"bool\"") != std::string::npos);
    CHECK(j.find("\"name\":\"RandomRange\"") != std::string::npos);
    CHECK(j.find("\"pure\":true") != std::string::npos);
    CHECK(j.find("{\"class\":\"Door\",\"name\":\"OnBlocked\",\"params\":[{\"name\":\"blocker\",\"type\":\"Entity\"},{\"name\":\"force\",\"type\":\"float\"}]}") != std::string::npos);
    CHECK(j.find("{\"class\":\"Door\",\"name\":\"OnOpened\",\"params\":[]}") != std::string::npos);
    CHECK(rs::Registry::Get().Classes().at("Door").base == "Entity");
    // C++ side of events
    Door d;
    int fired = 0, once = 0;
    d.OnOpened.Subscribe([&] { ++fired; });
    d.OnOpened.SubscribeOnce([&] { ++once; });
    d.Open();
    d.Open();
    CHECK(fired == 2 && once == 1);
    float seen = 0;
    d.OnBlocked.Subscribe([&](Entity*, float f) { seen = f; });
    d.OnBlocked(nullptr, 12.0f);
    CHECK(seen == 12.0f);
    // run-time invocation on raw slots (what the script host does)
    {
        const rs::MethodInfo* open = nullptr;
        const rs::MethodInfo* isOpen = nullptr;
        for (const rs::MethodInfo& m : rs::Registry::Get().Classes().at("Door").methods) { if (m.name == "Open") open = &m; if (m.name == "IsOpen") isOpen = &m; }
        CHECK(open && open->invoke);
        CHECK(isOpen && isOpen->invoke);
        Door d2;
        float speed = 2.0f;
        uint32_t bits;
        std::memcpy(&bits, &speed, 4);
        const uint64_t args[1] = {bits};
        if (open && open->invoke) open->invoke(&d2, args, nullptr);
        CHECK(d2.opened);
        uint64_t ret = 0;
        if (isOpen && isOpen->invoke) isOpen->invoke(&d2, nullptr, &ret);
        CHECK(ret == 1);
        // a free function
        const rs::MethodInfo* rr = nullptr;
        for (const rs::MethodInfo& m : rs::Registry::Get().Functions()) if (m.name == "RandomRange") rr = &m;
        CHECK(rr && rr->invoke);
        const uint64_t a2[2] = {10, 30};
        uint64_t out = 0;
        if (rr && rr->invoke) rr->invoke(nullptr, a2, &out);
        CHECK(static_cast<int64_t>(out) == 20);
    }
    // erased subscription (what the script host uses)
    {
        const rs::EventInfo* hit = nullptr;
        const rs::EventInfo* blocked = nullptr;
        for (const rs::EventInfo& e : rs::Registry::Get().Classes().at("Door").events) { if (e.name == "OnHit") hit = &e; if (e.name == "OnBlocked") blocked = &e; }
        CHECK(hit && hit->subscribe && hit->cancel);
        CHECK(blocked && !blocked->subscribe);   // an Entity* payload is not a plain slot value yet
        Door d3;
        float got = 0; int64_t cnt = 0; int calls = 0;
        const int id = hit->subscribe(&d3, [&](const uint64_t* v) { got = rs::FromSlot<float>(v[0]); cnt = static_cast<int64_t>(v[1]); ++calls; }, false);
        d3.OnHit(2.5f, 7);
        CHECK(calls == 1 && got == 2.5f && cnt == 7);
        CHECK(hit->cancel(&d3, id));
        d3.OnHit(1.0f, 1);
        CHECK(calls == 1);
    }
    if (argc > 1) { std::ofstream(argv[1]) << j; }
    std::printf(failures ? "FAILED\n" : "rsapi ok\n");
    return failures ? 1 : 0;
}
