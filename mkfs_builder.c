//gcc -O2 -std=c17 -Wall -Wextra mkfs_builder_skeleton.c -o mkfs_builder_skeleton
//./mkfs_builder_skeleton --image out.img --size-kib 180 --inodes 128
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <time.h>
#include <assert.h>

#define BS 4096u
#define INODE_SIZE 128u
#define ROOT_INO 1u

uint64_t g_random_seed = 0;

#pragma pack(push, 1)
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
_Static_assert(sizeof(superblock_t) == 116, "superblock must fit in one block");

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
    // zero crc area before computing
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c; // low 4 bytes carry the crc
}
// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void dirent_checksum_finalize(dirent64_t* de) {
    const uint8_t* p = (const uint8_t*)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++) x ^= p[i];   // covers ino(4) + type(1) + name(58)
    de->checksum = x;
}

static inline void set_bit(uint8_t* bm, uint32_t idx){ 
  bm[idx/8] |= (uint8_t)(1u << (idx%8)); 
}

static void die(const char* msg){
    fprintf(stderr, "Error: %s\n", msg);
    exit(EXIT_FAILURE);
}
static void die_errno(const char* msg){
    fprintf(stderr, "Error: %s: %s\n", msg, strerror(errno));
    exit(EXIT_FAILURE);
}

int main(int argc, char *argv[]) {
    crc32_init();
    
    char *image_path = NULL;
    uint64_t size_kib = 0;
    uint64_t inode_count = 0;
    

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) {
            image_path = argv[++i];
        } else if (strcmp(argv[i], "--size-kib") == 0 && i + 1 < argc) {
            size_kib = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--inodes") == 0 && i + 1 < argc) {
            inode_count = strtoull(argv[++i], NULL, 10);
        }
    }

    // Validating parameters
    if (!image_path || size_kib < 180 || size_kib > 4096 || size_kib % 4 != 0 ||
        inode_count < 128 || inode_count > 512) {
        fprintf(stderr, "Invalid parameters. Usage: --image <name> --size-kib <180..4096, multiple of 4> --inodes <128..512>\n");
        return EXIT_FAILURE;
    };

    uint64_t total_blocks = size_kib / 4; // 4 KiB blocks
    uint64_t inode_table_blocks = (inode_count + 31) / 32; // 32 inodes per block (4096 / 128)
    const uint64_t inode_bitmap_blocks = 1;
    const uint64_t data_bitmap_blocks = 1;
    const uint64_t superblock_blocks = 1;
    uint64_t inode_bitmap_start = 1; 
    uint64_t data_bitmap_start  = 2; 
    uint64_t inode_table_start  = 3; 
    uint64_t data_region_start  = inode_table_start + inode_table_blocks;
    uint64_t meta_blocks = superblock_blocks + inode_bitmap_blocks + data_bitmap_blocks + inode_table_blocks;
    uint64_t data_region_blocks = total_blocks - meta_blocks;

    // allocate entire image in memory
    uint64_t image_bytes = total_blocks * (uint64_t)BS;
    uint8_t* image = (uint8_t*)calloc(1, image_bytes);

    // Pointers to key regions
    superblock_t* sb = (superblock_t*)image; // block 0
    uint8_t* inode_bitmap = image + inode_bitmap_start * BS;
    uint8_t* data_bitmap  = image + data_bitmap_start  * BS;
    inode_t* inode_table  = (inode_t*)(image + inode_table_start * BS);
    uint8_t* data_region  = image + data_region_start * BS;


    // Fill superblock
    sb->magic = 0x4D565346u;
    sb->version = 1;
    sb->block_size = BS;
    sb->total_blocks = total_blocks;
    sb->inode_count = inode_count;
    sb->inode_bitmap_start = inode_bitmap_start;
    sb->inode_bitmap_blocks = inode_bitmap_blocks;
    sb->data_bitmap_start = data_bitmap_start;
    sb->data_bitmap_blocks = data_bitmap_blocks;
    sb->inode_table_start = inode_table_start;
    sb->inode_table_blocks = inode_table_blocks;
    sb->data_region_start = data_region_start;
    sb->data_region_blocks = data_region_blocks;
    sb->root_inode = ROOT_INO;
    time_t now = time(NULL);
    sb->mtime_epoch = (uint64_t)now;
    sb->flags = 0;


    // Root inode setup (inode #1 => index 0)
    inode_t* root = &inode_table[0];
    memset(root, 0, sizeof(*root));
    root->mode = 0040000;           
    root->links = 2;                 
    root->uid = 0; root->gid = 0;
    root->size_bytes = 2 * sizeof(dirent64_t);
    root->atime = root->mtime = root->ctime = (uint64_t)now;
    root->direct[0] = (uint32_t)data_region_start; 
    for(int i=2;i<12;i++) root->direct[i]=0;
    root->proj_id = 12;
    root->uid16_gid16 = 0;
    root->xattr_ptr = 0;

    // Bitmaps updated
    set_bit(inode_bitmap, 0);        
    set_bit(data_bitmap, 0);         

    // Creating directory entries for '.' and '..'
    dirent64_t* dir_block = (dirent64_t*)(data_region);
    memset(dir_block, 0, BS);
    dir_block[0].inode_no = ROOT_INO; 
    dir_block[0].type = 2; 
    memset(dir_block[0].name,0,sizeof(dir_block[0].name)); 
    dir_block[0].name[0]='.'; 
    dirent_checksum_finalize(&dir_block[0]);
    dir_block[1].inode_no = ROOT_INO; 
    dir_block[1].type = 2; 
    memset(dir_block[1].name,0,sizeof(dir_block[1].name)); 
    dir_block[1].name[0]='.'; dir_block[1].name[1]='.'; 
    dirent_checksum_finalize(&dir_block[1]);


    inode_crc_finalize(root);
    superblock_crc_finalize(sb);


    FILE* f = fopen(image_path, "wb");
    if(!f) die_errno("open output image");
    size_t written = fwrite(image, 1, image_bytes, f);
    if(written != image_bytes){ fclose(f); die("short write"); }
    fclose(f);

    free(image);
    return 0;
}