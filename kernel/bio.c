// Buffer cache.
//
// The buffer cache is a linked list of buf structures holding
// cached copies of disk block contents.  Caching disk blocks
// in memory reduces the number of disk reads and also provides
// a synchronization point for disk blocks used by multiple processes.
//
// Interface:
// * To get a buffer for a particular disk block, call bread.
// * After changing buffer data, call bwrite to write it to disk.
// * When done with the buffer, call brelse.
// * Do not use the buffer after calling brelse.
// * Only one process at a time can use a buffer,
//     so do not keep them longer than necessary.


#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"

struct bucket{
  struct spinlock lock;
  struct buf head;
  char lkname[10];
};

struct {
  struct spinlock lock;
  struct buf buf[NBUF];

  // Linked list of all buffers, through prev/next.
  // Sorted by how recently the buffer was used.
  // head.next is most recent, head.prev is least.
  struct bucket bk[NBUCKET];
} bcache;

extern uint ticks;

static
uint hash(uint dev, uint blockno) {
  uint value = (dev + blockno) % NBUCKET;
  return value;
}

void
binit(void)
{
  struct buf *b;

  for (int i = 0; i < NBUCKET; i++) {
    snprintf(bcache.bk[i].lkname, 10, "%s_%d", "bcache", i);
    initlock(&bcache.bk[i].lock, bcache.bk[i].lkname);
    bcache.bk[i].head.next = &bcache.bk[i].head;
    bcache.bk[i].head.prev = &bcache.bk[i].head;
  }

  for (int i = 0; i < NBUF; i++) {
    b = &bcache.buf[i];
    initsleeplock(&b->lock, "buffer");

    int bi = i % NBUCKET;  // 平均分桶
    // 插入 bucket[bi] 头部
    b->next = bcache.bk[bi].head.next;
    b->prev = &bcache.bk[bi].head;

    bcache.bk[bi].head.next->prev = b;
    bcache.bk[bi].head.next = b;
  }
  initlock(&bcache.lock, "bcache");
}

// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct bucket *bk;
  struct buf *b, *victim = 0;
  long int min_time = MAXVA;
  uint key;
  int victim_bk = -1;

  key = hash(dev, blockno);
  bk = &bcache.bk[key];

  acquire(&bk->lock);
  // find cache 
  for (b = bk->head.next; b != &bk->head; b = b->next) {
    if (b->dev == dev && b->blockno == blockno ) {
      b->refcnt++;
      release(&bk->lock);
      acquiresleep(&b->lock);
      return b;
    }
  } 

  // find victim 
  for (b = bk->head.next; b != &bk->head; b = b->next) {
    if (b->refcnt == 0 && b->timestamp < min_time) {
      victim = b;
      min_time = b->timestamp;
    }
  }

  if (!victim) {
    min_time = MAXVA;
    for (int i = 0; i < NBUCKET; i++) {
      if (i == key)
        continue;
      acquire(&bcache.bk[i].lock);
      for (b = bcache.bk[i].head.next; b != &bcache.bk[i].head; b = b->next) {
        if (b->refcnt == 0) {
          victim = b;
          victim_bk = i;
          break;
        }
      }
      if (victim)
        break;
      release(&bcache.bk[i].lock);
    }
  }
  if (victim) { 
    victim->dev = dev;
    victim->blockno = blockno;
    victim->valid = 0;
    victim->refcnt = 1;

    // delete old link list
    victim->prev->next = victim->next;
    victim->next->prev = victim->prev;
    if (victim_bk != -1)
      release(&bcache.bk[victim_bk].lock);

    // add to new link list
    victim->next = bk->head.next;
    victim->prev = &bk->head;
    bk->head.next->prev = victim;
    bk->head.next = victim;
    
    release(&bk->lock);
    acquiresleep(&victim->lock);
  } else {
    panic("bget: no buffers");
  }
  return victim;
}

// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;

  b = bget(dev, blockno);
  if(!b->valid) {
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }
  return b;
}

// Write b's contents to disk.  Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("bwrite");
  virtio_disk_rw(b, 1);
}

// Release a locked buffer.
// Move to the head of the most-recently-used list.
void
brelse(struct buf *b)
{
  uint key;

  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  key = hash(b->dev, b->blockno);
  acquire(&bcache.bk[key].lock); 
  b->refcnt--;
  if (b->refcnt == 0) {
    b->timestamp = ticks;
  }
  release(&bcache.bk[key].lock);
}

void
bpin(struct buf *b) {
  uint key;

  key = hash(b->dev, b->blockno);
  acquire(&bcache.bk[key].lock);
  b->refcnt++;
  release(&bcache.bk[key].lock);
}

void
bunpin(struct buf *b) {
  uint key;

  key = hash(b->dev, b->blockno);
  acquire(&bcache.bk[key].lock);
  b->refcnt--;
  release(&bcache.bk[key].lock);
}


