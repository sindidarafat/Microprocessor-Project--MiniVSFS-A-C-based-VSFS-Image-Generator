//gcc -O2 -std=c17 -Wall -Wextra mkfs_adder_skeleton.c -o mkfs_adder_skeleton
//./mkfs_adder_skeleton --input out.img --output out.img --file file_9.txt
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>

#define BS 4096u
#define INODE_SIZE 128u
#define ROOT_INO 1u
#define DIRECT_MAX 12
#define MINI_VSFS_MAGIC 0x4D565346u

#pragma pack(push,1)
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint64_t total_blocks;
    uint64_t inode_count;
    uint64_t inode_bitmap_start;
    uint64_t inode_bitmap_blocks;
    uint64_t data_bitmap_start;
    uint64_t data_bitmap_blocks;
    uint64_t inode_table_start;
    uint64_t inode_table_blocks;
    uint64_t data_region_start;
    uint64_t data_region_blocks;
    uint64_t root_inode;
    uint64_t mtime_epoch;
    uint32_t flags;
    uint32_t checksum;
} superblock_t;
#pragma pack(pop)
_Static_assert(sizeof(superblock_t)==116, "superblock must fit in one block");

#pragma pack(push,1)
typedef struct {
    uint16_t mode;
    uint16_t links;
    uint32_t uid;
    uint32_t gid;
    uint64_t size_bytes;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[12];
    uint32_t reserved_0;
    uint32_t reserved_1;
    uint32_t reserved_2;
    uint32_t proj_id;
    uint32_t uid16_gid16;
    uint64_t xattr_ptr;
    uint64_t inode_crc;
} inode_t;
#pragma pack(pop)
_Static_assert(sizeof(inode_t)==INODE_SIZE, "inode size mismatch");

#pragma pack(push,1)
typedef struct {
    uint32_t inode_no;
    uint8_t  type;
    char     name[58];
    uint8_t  checksum;
} dirent64_t;
#pragma pack(pop)
_Static_assert(sizeof(dirent64_t)==64, "dirent size mismatch");


// ==========================DO NOT CHANGE THIS PORTION=========================
// These functions are there for your help. You should refer to the specifications to see how you can use them.
// ====================================CRC32====================================
uint32_t CRC32_TAB[256];
void crc32_init(void){
    for (uint32_t i=0;i<256;i++){
        uint32_t c=i;
        for(int j=0;j<8;j++) c = (c&1)?(0xEDB88320u^(c>>1)):(c>>1);
        CRC32_TAB[i]=c;
    }
}
uint32_t crc32(const void* data, size_t n){
    const uint8_t* p=(const uint8_t*)data; uint32_t c=0xFFFFFFFFu;
    for(size_t i=0;i<n;i++) c = CRC32_TAB[(c^p[i])&0xFF] ^ (c>>8);
    return c ^ 0xFFFFFFFFu;
}
// ====================================CRC32====================================

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
static uint32_t superblock_crc_finalize(superblock_t *sb) {
    sb->checksum = 0;
    uint32_t s = crc32((void *) sb, BS - 4);
    sb->checksum = s;
    return s;
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void inode_crc_finalize(inode_t* ino){
    uint8_t tmp[INODE_SIZE]; memcpy(tmp, ino, INODE_SIZE);
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c;
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void dirent_checksum_finalize(dirent64_t* de) {
    const uint8_t* p = (const uint8_t*)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++) x ^= p[i];
    de->checksum = x;
}


static void die(const char* msg){ fprintf(stderr, "Error: %s\n", msg); exit(EXIT_FAILURE); }
static void die_errno(const char* msg){ fprintf(stderr, "Error: %s: %s\n", msg, strerror(errno)); exit(EXIT_FAILURE); }

static inline int test_bit(const uint8_t* bm, uint32_t idx){ return (bm[idx/8] >> (idx%8)) & 1u; }
static inline void set_bit(uint8_t* bm, uint32_t idx){ bm[idx/8] |= (uint8_t)(1u << (idx%8)); }

static uint64_t first_free_bit(const uint8_t* bm, uint64_t count){
    for(uint64_t i=0;i<count;i++) {
        if(!test_bit(bm,(uint32_t)i)) {
            return i;
        }
    }
    return UINT64_MAX;
}

static char* base_name(const char* path){ const char* s=strrchr(path,'/'); return (char*)(s? s+1:path); }

// ---------------- Main logic ----------------
int main(int argc, char *argv[]) {
    crc32_init();

    const char *input_path = NULL; 
    const char *output_path = NULL; 
    const char *host_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--input") && i + 1 < argc) {
            input_path = argv[++i];
        } else if (!strcmp(argv[i], "--output") && i + 1 < argc) {
            output_path = argv[++i];
        } else if (!strcmp(argv[i], "--file") && i + 1 < argc) {
            host_path = argv[++i];
        }
    }

    if (!input_path || !output_path || !host_path) {
        fprintf(stderr,"Usage: %s --input <in.img> --output <out.img> --file <hostfile>\n",argv[0]);
        return EXIT_FAILURE;
    }

    // loading entire input image into memory
    FILE *fi = fopen(input_path, "rb");

    if (!fi) {die_errno("open input image");}
    if (fseek(fi, 0, SEEK_END)) {die_errno("fseek input");}
    long fsz = ftell(fi);
    if (fsz < 0) {die_errno("ftell input");}
    rewind(fi);
    if (fsz % BS) {die("image size not multiple of block size");}

    uint8_t *image = (uint8_t *)malloc((size_t)fsz);
    if (fread(image, 1, (size_t)fsz, fi) != (size_t)fsz) {die("short read image");}
    fclose(fi);

    superblock_t *sb = (superblock_t *)image;
    if (sb->magic != MINI_VSFS_MAGIC) {die("bad magic");}
    if (sb->block_size != BS) {die("block size mismatch");}
    if ((uint64_t)fsz / BS != sb->total_blocks) {die("size mismatch vs superblock");}

    //reading host file contents
    FILE *hf = fopen(host_path, "rb");
    if (!hf) {die_errno("open host file");}
    if (fseek(hf, 0, SEEK_END)) {die_errno("fseek host");}
    long hsz = ftell(hf);
    if (hsz < 0) {die_errno("ftell host");}
    rewind(hf);
    if (hsz > (long)(DIRECT_MAX * BS)) {die("file too large for 12 direct pointers");}

    uint8_t *filebuf = (uint8_t *)malloc((size_t)hsz);
    if (fread(filebuf, 1, (size_t)hsz, hf) != (size_t)hsz) {die("short read host file");}
    fclose(hf);

    // locating metadata regions
    uint8_t *inode_bitmap = image + sb->inode_bitmap_start * BS;
    uint8_t *data_bitmap  = image + sb->data_bitmap_start  * BS;
    inode_t *inode_table  = (inode_t *)(image + sb->inode_table_start * BS);

    // finding free inode (first-fit)
    uint64_t inode_index = first_free_bit(inode_bitmap, sb->inode_count);
    if (inode_index == UINT64_MAX) {
        die("no free inode");
    }
    uint32_t inode_no = (uint32_t)(inode_index + 1); // 1-indexed

    inode_t *root = &inode_table[0];
    if (root->mode != 0040000) {
        die("root not directory");
    }

    //filename and validate length
    char *base = base_name(host_path);
    size_t name_len = strlen(base);
    if (name_len == 0 || name_len > 58) {
        die("invalid file name length");
    }

    //scaning root directory blocks for free slot & duplicate name
    size_t entries_per_block = BS / sizeof(dirent64_t);
    dirent64_t *New_dirent = NULL;
    for (int direct_index = 0; direct_index < DIRECT_MAX && root->direct[direct_index]; direct_index++) {
        uint32_t blk = root->direct[direct_index];
        if (blk < sb->data_region_start ||
            blk >= sb->data_region_start + sb->data_region_blocks) {
            die("root block out of range");
        }
        dirent64_t *entries = (dirent64_t *)(image + (uint64_t)blk * BS);
        for (size_t entry_index = 0; entry_index < entries_per_block; entry_index++) {
            dirent64_t *directory_entry = &entries[entry_index];
            if (directory_entry->inode_no) {
                if (!strncmp(directory_entry->name, base, 58)) {
                    die("file exists");
                }
            } else if (!New_dirent) {
                New_dirent = directory_entry;
                root->size_bytes += sizeof(dirent64_t);
                root->links += 1;
            }
        }
    }

    //if no slot, allocate new directory data block (if pointer free)
    if (!New_dirent) {
        int free_directIndex = -1;
        for (int i = 0; i < DIRECT_MAX; i++) {
            if (root->direct[i] == 0) {
                free_directIndex = i;
                break;
            }
        }
        if (free_directIndex == -1) {
            die("directory full (no direct ptr)");
        }
        uint64_t free_datablk = first_free_bit(data_bitmap, sb->data_region_blocks);
        if (free_datablk == UINT64_MAX) {
            die("no data blocks for directory grow");
        }
        set_bit(data_bitmap, (uint32_t)free_datablk);
        uint64_t abs_blk = sb->data_region_start + free_datablk;
        root->direct[free_directIndex] = (uint32_t)abs_blk;
        memset(image + abs_blk * BS, 0, BS);
        New_dirent = (dirent64_t *)(image + abs_blk * BS);
        root->size_bytes += sizeof(dirent64_t);
        root->links += 1;
    }

    //createing file inode
    inode_t *ino = &inode_table[inode_index];
    memset(ino, 0, sizeof(*ino));
    ino->mode = 0100000;            
    ino->links = 1;                 
    ino->uid = 0;
    ino->gid = 0;
    ino->size_bytes = (uint64_t)hsz;
    time_t now = time(NULL);
    ino->atime = (uint64_t)now;
    ino->mtime = (uint64_t)now;
    ino->ctime = (uint64_t)now;

    //allocating data blocks for file (first-fit)
    size_t remaining = (size_t)hsz;
    const uint8_t *src = filebuf;
    int blk_idx = 0;
    while (remaining > 0 && blk_idx < DIRECT_MAX) {
        uint64_t rel = first_free_bit(data_bitmap, sb->data_region_blocks);
        if (rel == UINT64_MAX) {
            die("no data blocks for file");
        }
        set_bit(data_bitmap, (uint32_t)rel);
        uint64_t abs = sb->data_region_start + rel;
        ino->direct[blk_idx++] = (uint32_t)abs;
        uint8_t *dst = image + abs * BS;
        size_t to_copy = (remaining < BS) ? remaining : BS;
        memcpy(dst, src, to_copy);
        if (to_copy < BS) {
            memset(dst + to_copy, 0, BS - to_copy);
        }
        src += to_copy;
        remaining -= to_copy;
    }
    if (remaining > 0) {
        die("file truncated (exceeded 12 direct)");
    }

    //marking inode allocated
    set_bit(inode_bitmap, (uint32_t)inode_index);

    //filling directory entry
    memset(New_dirent, 0, sizeof(*New_dirent));
    New_dirent->inode_no = inode_no;
    New_dirent->type = 1;
    memset(New_dirent->name, 0, sizeof(New_dirent->name));
    memcpy(New_dirent->name, base, name_len);
    dirent_checksum_finalize(New_dirent);

    inode_crc_finalize(ino);
    inode_crc_finalize(root);
    sb->mtime_epoch = (uint64_t)now;
    superblock_crc_finalize(sb);


    FILE *fo = fopen(output_path, "wb");
    if (!fo) {
        die_errno("open output");
    }
    if (fwrite(image, 1, (size_t)fsz, fo) != (size_t)fsz) {
        fclose(fo);
        die("short write output");
    }
    fclose(fo);

    free(filebuf);
    free(image);
    return 0;
}
