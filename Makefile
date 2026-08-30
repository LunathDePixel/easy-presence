SDK_INCLUDE := sdk/discord_social_sdk/include
SDK_LIB := sdk/discord_social_sdk/lib/release
CXXFLAGS := -std=c++20 -I$(SDK_INCLUDE)
LDFLAGS := -L$(SDK_LIB) -ldiscord_partner_sdk -Wl,-rpath,'$$ORIGIN/../$(SDK_LIB)'

.PHONY: all daemon harness clean

all: daemon harness

daemon:
	g++ $(CXXFLAGS) -o daemon/daemon daemon/daemon.cpp $(LDFLAGS)

harness:
	g++ $(CXXFLAGS) -o harness/harness harness/main.cpp $(LDFLAGS)

clean:
	rm -f daemon/daemon harness/harness
