#pragma once

#include <windows.h>

#include <memory>

namespace API
{
	struct FreeVirtualAllocation
	{
		void operator()(void* address) const noexcept
		{
			VirtualFree(address, 0, MEM_RELEASE);
		}
	};

	using VirtualAllocation = std::unique_ptr<void, FreeVirtualAllocation>;
}
