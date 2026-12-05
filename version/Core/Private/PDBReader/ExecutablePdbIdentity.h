#pragma once

#include <windows.h>
#include <cstddef>
#include <cstring>
#include <stdexcept>

namespace API
{
	struct ExecutablePdbIdentity
	{
		GUID guid;
		DWORD age;
	};

	inline ExecutablePdbIdentity ReadExecutablePdbIdentity(const void* image)
	{
		const auto* base = static_cast<const std::byte*>(image);
		const auto readable = [&](const void* pointer, std::size_t size)
		{
			MEMORY_BASIC_INFORMATION region{};
			if (VirtualQuery(pointer, &region, sizeof(region)) != sizeof(region)
				|| region.AllocationBase != image || region.State != MEM_COMMIT
				|| (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
				return false;
			const auto within = static_cast<const std::byte*>(pointer) - static_cast<const std::byte*>(region.BaseAddress);
			return within >= 0 && static_cast<std::size_t>(within) <= region.RegionSize
				&& size <= region.RegionSize - static_cast<std::size_t>(within);
		};

		if (!base || !readable(base, sizeof(IMAGE_DOS_HEADER)))
			throw std::runtime_error("Cannot read the server executable header");
		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(IMAGE_DOS_HEADER)
			|| dos->e_lfanew > 1024 * 1024 || !readable(base + dos->e_lfanew, sizeof(IMAGE_NT_HEADERS64)))
			throw std::runtime_error("Invalid server executable header");

		const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
		if (pe->Signature != IMAGE_NT_SIGNATURE || pe->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
			|| pe->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG)
			throw std::runtime_error("Server executable has no PE32+ debug directory");

		const auto& debug = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
		const auto in_image = [&](DWORD offset, std::size_t size)
		{
			return offset != 0 && offset <= pe->OptionalHeader.SizeOfImage
				&& size <= pe->OptionalHeader.SizeOfImage - offset && readable(base + offset, size);
		};

		if (debug.Size % sizeof(IMAGE_DEBUG_DIRECTORY) != 0 || !in_image(debug.VirtualAddress, debug.Size))
			throw std::runtime_error("Cannot read the server executable's debug directory");

		const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + debug.VirtualAddress);
		for (std::size_t i = 0; i < debug.Size / sizeof(*entries); ++i)
		{
			const auto& entry = entries[i];
			constexpr std::size_t rsds_header_size = 4 + sizeof(GUID) + sizeof(DWORD);
			if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.SizeOfData < rsds_header_size
				|| !in_image(entry.AddressOfRawData, rsds_header_size))
				continue;
			const auto* record = base + entry.AddressOfRawData;
			if (std::memcmp(record, "RSDS", 4) != 0)
				continue;

			ExecutablePdbIdentity identity{};
			std::memcpy(&identity.guid, record + 4, sizeof(identity.guid));
			std::memcpy(&identity.age, record + 4 + sizeof(identity.guid), sizeof(identity.age));
			return identity;
		}
		throw std::runtime_error("The server executable has no CodeView RSDS identity");
	}
}
