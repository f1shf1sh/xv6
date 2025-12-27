// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
  int npages;
} kmem[NCPU];

void
kinit()
{
  for (int i = 0; i < NCPU; i++) {
    char *title = "kmem";
    char name[7];
    snprintf(name, 6, "%s_%d", title, i);
    initlock(&kmem[i].lock, "kmem");
  }
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  uint npage;
  int base, extra;
  uint ncpupg;

  p = (char*)PGROUNDUP((uint64)pa_start);
  npage = (pa_end - (void*)p) / PGSIZE;
  base = npage / NCPU;
  extra = npage % NCPU;

  for (int i = 0; i < NCPU; i++) {
    if (extra > 0)
      ncpupg = base+1;
    else 
      ncpupg = base;
    
    kmem[i].npages = ncpupg; 
    struct run *r = 0;
    for (int idx = 0; idx < ncpupg; idx++) {
      // add pg to kmem freelsit
      r = (struct run*)(p + (idx*PGSIZE)); 
      r->next = kmem[i].freelist;
      kmem[i].freelist = r;
    }
    p += ncpupg * PGSIZE;
    extra--;
  }
}

// Free the page of physical memory pointed at by v,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;
  int cpu_id = cpuid();

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem[cpu_id].lock);
  r->next = kmem[cpu_id].freelist;
  kmem[cpu_id].freelist = r;
  kmem[cpu_id].npages++;
  release(&kmem[cpu_id].lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;
  int cpu_id = cpuid();
  int max_cpu = -1;
  int max_pages = 0;

  acquire(&kmem[cpu_id].lock);
  r = kmem[cpu_id].freelist;
  if(r) {
    kmem[cpu_id].freelist = r->next;
    kmem[cpu_id].npages--;
    memset((char*)r, 5, PGSIZE); // fill with junk
    release(&kmem[cpu_id].lock);
    return (void*)r;
  }
  release(&kmem[cpu_id].lock);

  // 2. 从其他 CPU steal
  for (int i = 0; i < NCPU; i++) {
    if (i == cpu_id)
      continue;
    acquire(&kmem[i].lock);
    int n = kmem[i].npages;
    release(&kmem[i].lock);
    if (n > max_pages) {
      max_pages = n;
      max_cpu = i;
    }
  }

  if (max_cpu == -1)
    return (void*)r;

  acquire(&kmem[max_cpu].lock);
  r = kmem[max_cpu].freelist;
  if (r) {
    kmem[max_cpu].freelist = r->next;
    kmem[max_cpu].npages--;
  }
  release(&kmem[max_cpu].lock);

  if (r) 
    memset((char*)r, 5, PGSIZE);
  
  return (void*)r;
}
