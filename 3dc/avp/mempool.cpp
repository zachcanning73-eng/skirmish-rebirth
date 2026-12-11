#include "ourasert.h"
#include "mem3dc.h"
#include "mempool.h"

#if USE_LEVEL_MEMORY_POOL

#define MAX_NUM_MEMORY_BLOCK 80
#define MEMORY_BLOCK_SIZE (8*1024*1024)

static char* MemoryBlocks[MAX_NUM_MEMORY_BLOCK];
static int CurrentMemoryBlock =-1;

static char* MemoryPoolPtr = 0;
static size_t MemoryLeft = 0;

void* PoolAllocateMem(size_t amount)
{
	char *retval;

	if (amount == 0)
		return 0;

	if (amount > MEMORY_BLOCK_SIZE)
		return AllocateMem(amount);

	if (amount > MemoryLeft)
	{
		if (CurrentMemoryBlock + 1 >= MAX_NUM_MEMORY_BLOCK)
			return AllocateMem(amount);

		CurrentMemoryBlock++;
		MemoryBlocks[CurrentMemoryBlock] = (char*)AllocateMem(MEMORY_BLOCK_SIZE);
		if (!MemoryBlocks[CurrentMemoryBlock])
		{
			CurrentMemoryBlock--;
			return AllocateMem(amount);
		}

		MemoryLeft = MEMORY_BLOCK_SIZE;
		MemoryPoolPtr = MemoryBlocks[CurrentMemoryBlock];
	}

	retval = MemoryPoolPtr;
	MemoryLeft -= amount;
	MemoryPoolPtr += amount;

	return (void*)retval;
}


void ClearMemoryPool()
{
	for (int i = 0; i <= CurrentMemoryBlock; i++)
	{
		DeallocateMem(MemoryBlocks[i]);
		MemoryBlocks[i] = 0;
	}
	CurrentMemoryBlock =- 1;
	MemoryPoolPtr = 0;
	MemoryLeft = 0;
}

#endif

