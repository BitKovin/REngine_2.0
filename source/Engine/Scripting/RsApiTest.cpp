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
    if (argc > 1) { std::ofstream(argv[1]) << j; }
    std::printf(failures ? "FAILED\n" : "rsapi ok\n");
    return failures ? 1 : 0;
}
