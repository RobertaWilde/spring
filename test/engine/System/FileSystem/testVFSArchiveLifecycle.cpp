/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#define CATCH_CONFIG_MAIN
#include "lib/catch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "System/FileSystem/ArchiveLoader.h"
#include "System/FileSystem/ArchiveScanner.h"
#include "System/FileSystem/Archives/DirArchive.h"
#include "System/FileSystem/Archives/IArchive.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/VFSHandler.h"
#include "System/Info.h"

namespace {

struct FakeArchiveSpec {
	std::map<std::string, std::string> files;
	std::size_t payloadBytes = 64 * 1024;
	bool failOpen = false;
};

struct TestState {
	std::unordered_map<std::string, FakeArchiveSpec> archiveSpecs;
	std::unordered_map<std::string, std::vector<std::string>> dependencies;
	std::unordered_map<std::string, int> modTypes;

	std::atomic<int> liveArchives{0};
	std::atomic<std::size_t> liveBytes{0};
	std::atomic<std::size_t> peakBytes{0};

	std::function<void()> getFileHook;

	void Reset() {
		archiveSpecs.clear();
		dependencies.clear();
		modTypes.clear();
		liveArchives.store(0);
		liveBytes.store(0);
		peakBytes.store(0);
		getFileHook = nullptr;
	}
};

TestState& State() {
	static TestState state;
	return state;
}

std::string ArchivePath(const std::string& name) {
	return "/vfs/" + name + ".sdz";
}

std::string Payload(std::size_t size, char fill) {
	return std::string(size, fill);
}

class FakeArchive : public IArchive
{
public:
	FakeArchive(const std::string& archiveFile, const FakeArchiveSpec& spec)
		: IArchive(archiveFile)
		, spec(spec)
	{
		fileNames.reserve(spec.files.size());
		payloadBytes = spec.payloadBytes;

		// Keep the fake archive's heap footprint stable and measurable.
		payload.assign(payloadBytes, static_cast<char>(fileNames.size() + 1));

		unsigned int fid = 0;
		for (const auto& pair: spec.files) {
			fileNames.push_back(pair.first);
			lcNameIndex.emplace(pair.first, fid++);
		}

		State().liveArchives.fetch_add(1, std::memory_order_relaxed);
		const std::size_t previous = State().liveBytes.fetch_add(payloadBytes, std::memory_order_relaxed);
		const std::size_t current = previous + payloadBytes;

		std::size_t peak = State().peakBytes.load(std::memory_order_relaxed);
		while (current > peak && !State().peakBytes.compare_exchange_weak(peak, current, std::memory_order_relaxed)) {
		}
	}

	~FakeArchive() override {
		State().liveBytes.fetch_sub(payloadBytes, std::memory_order_relaxed);
		State().liveArchives.fetch_sub(1, std::memory_order_relaxed);
	}

	int GetType() const override { return ARCHIVE_TYPE_SDZ; }
	bool IsOpen() override { return true; }
	unsigned int NumFiles() const override { return fileNames.size(); }

	bool GetFile(unsigned int fid, std::vector<std::uint8_t>& buffer) override {
		if (fid >= fileNames.size())
			return false;

		if (State().getFileHook != nullptr)
			State().getFileHook();

		const std::string& contents = spec.files.at(fileNames[fid]);
		buffer.assign(contents.begin(), contents.end());
		return true;
	}

	void FileInfoName(unsigned int fid, std::string& name) const override {
		name = (fid < fileNames.size()) ? fileNames[fid] : "";
	}

	void FileInfoSize(unsigned int fid, int& size) const override {
		size = (fid < fileNames.size()) ? spec.files.at(fileNames[fid]).size() : 0;
	}

private:
	FakeArchiveSpec spec;
	std::vector<std::string> fileNames;
	std::vector<char> payload;
	std::size_t payloadBytes = 0;
};

} // anonymous namespace


// Minimal scanner/loader decoupling lets the lifecycle test exercise the
// production CVFSHandler implementation without a full engine installation.

CArchiveScanner* archiveScanner = nullptr;

CArchiveScanner::CArchiveScanner() = default;
CArchiveScanner::~CArchiveScanner() = default;

void CArchiveScanner::ArchiveData::SetInfoItemValueInteger(const std::string& key, int value)
{
	for (auto& pair: infoItems) {
		if (pair.first == key) {
			pair.second.valueType = INFO_VALUE_TYPE_INTEGER;
			pair.second.value.typeInteger = value;
			return;
		}
	}

	infoItems.emplace_back(key, InfoItem(key, "", value));
	std::sort(infoItems.begin(), infoItems.end(), [](const auto& a, const auto& b) { return (a.first < b.first); });
}

int CArchiveScanner::ArchiveData::GetInfoValueInteger(const std::string& key) const
{
	for (const auto& pair: infoItems) {
		if (pair.first == key && pair.second.valueType == INFO_VALUE_TYPE_INTEGER)
			return pair.second.value.typeInteger;
	}

	return 0;
}

CArchiveScanner::ArchiveData CArchiveScanner::GetArchiveData(const std::string& versionedName) const
{
	ArchiveData data;
	data.SetInfoItemValueInteger("modType", State().modTypes.at(versionedName));
	return data;
}

std::string CArchiveScanner::ArchiveFromName(const std::string& versionedName) const {
	return versionedName + ".sdz";
}

std::string CArchiveScanner::GetArchivePath(const std::string&) const {
	return "/vfs/";
}

std::string CArchiveScanner::NameFromArchive(const std::string& archiveName) const {
	return archiveName;
}

std::vector<std::string> CArchiveScanner::GetAllArchivesUsedBy(const std::string& rootArchive) const
{
	const auto it = State().dependencies.find(rootArchive);
	return (it == State().dependencies.end()) ? std::vector<std::string>{} : it->second;
}

CArchiveLoader::CArchiveLoader() = default;

const CArchiveLoader& CArchiveLoader::GetInstance() {
	static const CArchiveLoader loader;
	return loader;
}

bool CArchiveLoader::IsArchiveFile(const std::string&) const {
	return true;
}

IArchive* CArchiveLoader::OpenArchive(const std::string& fileName, const std::string&) const
{
	const auto it = State().archiveSpecs.find(fileName);
	if (it == State().archiveSpecs.end() || it->second.failOpen)
		return nullptr;

	return new FakeArchive(fileName, it->second);
}

unsigned int IArchive::FindFile(const std::string& filePath) const
{
	const auto it = lcNameIndex.find(filePath);
	return (it == lcNameIndex.end()) ? NumFiles() : it->second;
}

bool IArchive::GetFile(const std::string& name, std::vector<std::uint8_t>& buffer)
{
	const unsigned int fid = FindFile(name);
	return IsFileId(fid) && GetFile(fid, buffer);
}

bool IArchive::CalcHash(std::uint32_t, std::uint8_t*, std::vector<std::uint8_t>&) {
	return false;
}

std::string FileSystem::GetDirectory(const std::string& path)
{
	const std::size_t slash = path.find_last_of("/\\");
	return (slash == std::string::npos) ? "" : path.substr(0, slash + 1);
}

std::string FileSystem::GetFilename(const std::string& path)
{
	const std::size_t slash = path.find_last_of("/\\");
	return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

std::string& FileSystem::ForwardSlashes(std::string& path)
{
	std::replace(path.begin(), path.end(), '\\', '/');
	return path;
}

extern "C" {
bool log_frontend_isEnabled(int, const char*) { return false; }
void log_frontend_register_section(const char*) {}
void log_frontend_register_runtime_section(int, const char*) {}
void log_frontend_record(int, const char*, const char*, ...) {}
void log_frontend_cleanup() {}
}

CDirArchive::CDirArchive(const std::string& archiveName): IArchive(archiveName) {}
bool CDirArchive::GetFile(unsigned int, std::vector<std::uint8_t>&) { return false; }
void CDirArchive::FileInfoName(unsigned int, std::string& name) const { name.clear(); }
void CDirArchive::FileInfoSize(unsigned int, int& size) const { size = 0; }


namespace {

void ResetState()
{
	State().Reset();
}

void AddArchiveSpec(const std::string& name, std::map<std::string, std::string> files, int modType, std::size_t bytes = 64 * 1024)
{
	FakeArchiveSpec spec;
	spec.files = std::move(files);
	spec.payloadBytes = bytes;

	State().archiveSpecs[ArchivePath(name)] = std::move(spec);
	State().modTypes[name] = modType;
}

void AddDependencies(const std::string& root, std::vector<std::string> dependencies) {
	State().dependencies[root] = std::move(dependencies);
}

void PrepareScanner()
{
	static CArchiveScanner scanner;
	archiveScanner = &scanner;
}

} // anonymous namespace


TEST_CASE("VFS archive lease survives overlapping unload")
{
	ResetState();
	PrepareScanner();
	AddArchiveSpec(CArchiveScanner::GetSpringBaseContentName(), {}, 4);
	AddArchiveSpec("scene-a", {{"data/read.bin", "lease-is-alive"}}, 1);
	AddDependencies("scene-a", {"scene-a"});

	CVFSHandler vfs("lease-test");
	REQUIRE(vfs.AddArchiveWithDeps("scene-a", false));

	std::atomic<bool> readStarted{false};
	std::atomic<bool> allowRead{false};
	State().getFileHook = [&]() {
		readStarted.store(true, std::memory_order_release);

		while (!allowRead.load(std::memory_order_acquire))
			std::this_thread::yield();
	};

	std::vector<std::uint8_t> contents;
	std::thread reader([&]() {
		vfs.LoadFile("data/read.bin", contents, CVFSHandler::Mod);
	});

	while (!readStarted.load(std::memory_order_acquire))
		std::this_thread::yield();

	const int liveBeforeUnload = State().liveArchives.load();
	REQUIRE(vfs.RemoveArchive("scene-a"));
	CHECK(State().liveArchives.load() == liveBeforeUnload);

	allowRead.store(true, std::memory_order_release);
	reader.join();

	CHECK(std::string(contents.begin(), contents.end()) == "lease-is-alive");
	CHECK(State().liveArchives.load() == 1);
	State().getFileHook = nullptr;
}


TEST_CASE("VFS dependency load rolls back partial scene state")
{
	ResetState();
	PrepareScanner();
	AddArchiveSpec(CArchiveScanner::GetSpringBaseContentName(), {}, 4);
	AddArchiveSpec("scene-good", {{"data/good.bin", "good"}}, 1);
	AddDependencies("scene-bad", {"scene-good", "scene-broken"});

	FakeArchiveSpec brokenSpec;
	brokenSpec.failOpen = true;
	State().archiveSpecs[ArchivePath("scene-broken")] = brokenSpec;
	State().modTypes["scene-broken"] = 1;

	CVFSHandler vfs("rollback-test");
	CHECK_THROWS(vfs.AddArchiveWithDeps("scene-bad", false));
	CHECK_FALSE(vfs.HasArchive("scene-good"));
	CHECK(State().liveArchives.load() == 1);

	std::vector<std::uint8_t> contents;
	CHECK(vfs.LoadFile("data/good.bin", contents, CVFSHandler::Mod) == -1);
}


TEST_CASE("VFS 1000 scene switches have bounded memory and p99 latency")
{
	ResetState();
	PrepareScanner();
	AddArchiveSpec(CArchiveScanner::GetSpringBaseContentName(), {}, 4, 4 * 1024);
	AddArchiveSpec("scene-loop", {{"data/loop.bin", Payload(32 * 1024, 'x')}}, 1, 32 * 1024);
	AddDependencies("scene-loop", {"scene-loop"});

	CVFSHandler vfs("loop-test");

	std::vector<double> durations;
	durations.reserve(1000);

	std::vector<std::uint8_t> contents;
	for (int i = 0; i < 1000; ++i) {
		const auto start = std::chrono::steady_clock::now();

		REQUIRE(vfs.AddArchiveWithDeps("scene-loop", false));
		REQUIRE(vfs.LoadFile("data/loop.bin", contents, CVFSHandler::Mod) == 1);

		// Alternate between stashing the scene and consuming the stash.
		if ((i & 1) == 0) {
			vfs.UnMapArchives(true);
		} else {
			REQUIRE(vfs.RemoveArchive("scene-loop"));
		}

		const auto stop = std::chrono::steady_clock::now();
		durations.push_back(std::chrono::duration<double, std::milli>(stop - start).count());

		REQUIRE(State().liveArchives.load() == (((i & 1) == 0) ? 2 : 1));
	}

	std::sort(durations.begin(), durations.end());
	const double p99 = durations[(durations.size() * 99) / 100];

	CHECK(p99 < 800.0);
	CHECK(State().liveArchives.load() == 1);
	CHECK(State().peakBytes.load() <= (64 * 1024));
	CHECK(contents.size() == 32 * 1024);
}


TEST_CASE("VFS concurrent load and unload keeps every lease valid")
{
	ResetState();
	PrepareScanner();
	AddArchiveSpec(CArchiveScanner::GetSpringBaseContentName(), {}, 4);

	for (int i = 0; i < 4; ++i) {
		const std::string scene = "scene-" + std::to_string(i);
		AddArchiveSpec(scene, {{"data/shared.bin", Payload(4 * 1024, 'a' + i)}}, 1);
		AddDependencies(scene, {scene});
	}

	CVFSHandler vfs("concurrency-test");
	std::atomic<bool> stopReaders{false};
	std::atomic<int> successfulReads{0};

	std::vector<std::thread> readers;
	for (int i = 0; i < 4; ++i) {
		readers.emplace_back([&]() {
			std::vector<std::uint8_t> contents;
			while (!stopReaders.load(std::memory_order_acquire)) {
				if (vfs.LoadFile("data/shared.bin", contents, CVFSHandler::Mod) == 1)
					successfulReads.fetch_add(1, std::memory_order_relaxed);
			}
		});
	}

	std::vector<std::thread> writers;
	for (int i = 0; i < 4; ++i) {
		const std::string scene = "scene-" + std::to_string(i);
		writers.emplace_back([&, scene]() {
			for (int j = 0; j < 200; ++j) {
				vfs.AddArchiveWithDeps(scene, false);
				vfs.RemoveArchive(scene);
			}
		});
	}

	for (std::thread& writer: writers)
		writer.join();

	stopReaders.store(true, std::memory_order_release);
	for (std::thread& reader: readers)
		reader.join();

	CHECK(successfulReads.load() > 0);
	CHECK(State().liveArchives.load() == 1);
}
