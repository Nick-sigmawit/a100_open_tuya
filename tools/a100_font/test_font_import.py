"""Host-only execution of production font C module with real temporary files/SHA256."""
import base64
import ctypes
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

class FontFirmwareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d/'stub.h').write_text("""
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define OPRT_OK 0
#define BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 1
#define A100_STORAGE_FONTS "/font"
typedef void *TUYA_FILE;
typedef void *TUYA_DIR;
typedef void *TUYA_FILEINFO;
typedef bool BOOL_T;
typedef void *TAL_HASH_HANDLE;
bool a100_storage_is_ready(void);
int a100_storage_capacity(uint64_t *,uint64_t *);

void tal_system_sleep(unsigned ms);
uint32_t tal_system_get_millisecond(void);
TUYA_FILE tkl_fopen(const char *,const char *);
int tkl_fclose(TUYA_FILE);
int tkl_fread(void *,size_t,TUYA_FILE);
int tkl_fwrite(void *,size_t,TUYA_FILE);
int tkl_fsync(int);
int tkl_fs_remove(const char *);
int tkl_fs_rename(const char *,const char *);
int tkl_fs_is_exist(const char *,BOOL_T *);
int tkl_fs_mkdir(const char *);
int tkl_dir_open(const char *,TUYA_DIR *);
int tkl_dir_close(TUYA_DIR);
int tkl_dir_read(TUYA_DIR,TUYA_FILEINFO *);
int tkl_dir_name(TUYA_FILEINFO,const char **);

int tal_sha256_create_init(TAL_HASH_HANDLE *);
int tal_sha256_starts_ret(TAL_HASH_HANDLE,int);
int tal_sha256_update_ret(TAL_HASH_HANDLE,const uint8_t *,size_t);
int tal_sha256_finish_ret(TAL_HASH_HANDLE,uint8_t *);
int tal_sha256_free(TAL_HASH_HANDLE);
""")
        for h in ('tuya_cloud_types','tal_hash','tal_system','tkl_fs'):
            (d/(h+'.h')).write_text('#include "stub.h"\n')
        source = '#include "' + str(ROOT/'apps/tuya.ai/your_chat_bot/src/a100_font_import.c') + '"\n'
        source += r"""
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct {uint8_t *data;size_t size;} hash_ctx;
static void (*hash_callback)(const uint8_t *,size_t,uint8_t *);
void set_hash(void (*cb)(const uint8_t *,size_t,uint8_t *)) {hash_callback=cb;}
void a100_font_diag(char stage,uint32_t a,uint32_t b){(void)stage;(void)a;(void)b;}
static uint32_t tick;
static int ready=1, io_fail, rename_fail;
static uint64_t free_bytes=32000000;
static char base[512];
void setup(const char *p) {reset_state();snprintf(base,sizeof(base),"%s",p);ready=1;io_fail=0;rename_fail=0;free_bytes=32000000;tick=0;}
void faults(int io,int ren) {io_fail=io;rename_fail=ren;}
void space(uint64_t n) {free_bytes=n;}
void advance(uint32_t n) {tick+=n;}
void tal_system_sleep(unsigned ms) {tick+=ms;}
void mounted(int n) {ready=n;}
bool a100_storage_is_ready(void) {return ready;}
int a100_storage_capacity(uint64_t *a,uint64_t *t) {*a=free_bytes;*t=32000000;return 0;}
void a100_storage_changed(void) {}
uint32_t tal_system_get_millisecond(void) {return tick;}
static void path(char out[1024],const char *p) {snprintf(out,1024,"%s%s",base,p);}
TUYA_FILE tkl_fopen(const char *p,const char *mode) {
 char file[1024];path(file,p);int fd=open(file,mode[0]=='w'?O_CREAT|O_TRUNC|O_WRONLY:O_RDONLY,0600);
 return fd<0?NULL:(void *)(intptr_t)fd;
}
int tkl_fclose(TUYA_FILE f) {return close((int)(intptr_t)f);}
int tkl_fread(void *b,size_t n,TUYA_FILE f) {return (int)read((int)(intptr_t)f,b,n);}
int tkl_fwrite(void *b,size_t n,TUYA_FILE f) {return io_fail?-1:(int)write((int)(intptr_t)f,b,n);}
int tkl_fsync(int f) {return fsync(f);}
int tkl_fs_remove(const char *p) {char file[1024];path(file,p);struct stat st;if(stat(file,&st))return -1;return S_ISDIR(st.st_mode)?rmdir(file):unlink(file);}
int tkl_fs_rename(const char *a,const char *b) {char aa[1024],bb[1024];path(aa,a);path(bb,b);return rename_fail?-1:rename(aa,bb);}
int tkl_fs_is_exist(const char *p,BOOL_T *yes) {char f[1024];path(f,p);struct stat st;*yes=stat(f,&st)==0;return 0;}
int tkl_fs_mkdir(const char *p) {char f[1024];path(f,p);return mkdir(f,0700);}
int tkl_dir_open(const char *p,TUYA_DIR *out) {char f[1024];path(f,p);*out=opendir(f);return *out?0:-1;}
int tkl_dir_close(TUYA_DIR d) {return closedir(d);}
int tkl_dir_read(TUYA_DIR d,TUYA_FILEINFO *out) {*out=readdir(d);return *out?0:-1;}
int tkl_dir_name(TUYA_FILEINFO i,const char **n) {*n=((struct dirent *)i)->d_name;return 0;}
int tal_sha256_create_init(TAL_HASH_HANDLE *c) {*c=calloc(1,sizeof(hash_ctx));return *c?0:-1;}
int tal_sha256_starts_ret(TAL_HASH_HANDLE c,int mode) {(void)c;(void)mode;return 0;}
int tal_sha256_update_ret(TAL_HASH_HANDLE c,const uint8_t *p,size_t n) {hash_ctx *h=c;h->data=realloc(h->data,h->size+n);if(!h->data)return -1;memcpy(h->data+h->size,p,n);h->size+=n;return 0;}
int tal_sha256_finish_ret(TAL_HASH_HANDLE c,uint8_t *p) {hash_ctx *h=c;hash_callback(h->data,h->size,p);return 0;}
int tal_sha256_free(TAL_HASH_HANDLE c) {hash_ctx *h=c;free(h->data);free(h);return 0;}
"""
        (d/'test.c').write_text(source + getattr(cls, 'extra_source', ''))
        subprocess.run(['cc','-std=c99','-Wall','-Wextra','-Werror','-shared','-fPIC',
                        '-I'+str(d),'-I'+str(ROOT/'apps/tuya.ai/your_chat_bot/include'),
                        str(d/'test.c'),'-o',str(d/'test.so')],check=True)
        cls.lib = ctypes.CDLL(str(d/'test.so'))
        cls.lib.a100_font_import_command.restype = ctypes.c_char_p
        cls.lib.a100_font_import_command.argtypes = [ctypes.c_char_p,ctypes.c_char_p,ctypes.c_char_p]
        cls.lib.space.argtypes = [ctypes.c_uint64]
        callback_type = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p)
        def digest(data, size, output):
            ctypes.memmove(output, hashlib.sha256(ctypes.string_at(data, size)).digest(), 32)
        cls.hash_callback = callback_type(digest)
        cls.lib.set_hash.argtypes = [callback_type]
        cls.lib.set_hash(cls.hash_callback)
    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()
    def setUp(self):
        self.files = tempfile.TemporaryDirectory()
        self.addCleanup(self.files.cleanup)
        self.root = Path(self.files.name)
        self.lib.setup(str(self.root).encode())
        self.old = b'original-font'
        (self.root/'font').mkdir()
        (self.root/'font/cn.ttf').write_bytes(self.old)
        (self.root/'font/jp.ttf').write_bytes(b'old-jp')
        (self.root/'font/kr.ttf').write_bytes(b'old-kr')
        (self.root/'role_img').mkdir()
        (self.root/'role_img/keep.gif').write_bytes(b'keep-role')
        self.data = b'\x00\x01\x00\x00' + bytes(range(256))*9
        self.sha = hashlib.sha256(self.data).hexdigest()
    def call(self, cmd, payload='-'):
        out = ctypes.create_string_buffer(65)
        err = self.lib.a100_font_import_command(cmd.encode(),payload.encode(),out)
        return ('ERR',err.decode()) if err else ('OK',out.value.decode())
    def begin(self):
        self.assertEqual(self.call('FNSET','1234abcd:1'),('OK','READY'))
        self.assertEqual(self.call('FNFILE','cn.ttf'),('OK','READY'))
        self.assertEqual(self.call('FNHASH',self.sha),('OK','READY'))
        self.assertEqual(self.call('FNBEGIN',str(len(self.data))),('OK','0'))
    def send(self, duplicate=False):
        for offset in range(0,len(self.data),168):
            block=self.data[offset:offset+168]
            body=f'{offset:06x}:'+base64.urlsafe_b64encode(block).decode().rstrip('=')
            expected=('OK',str(offset+len(block)))
            self.assertEqual(self.call('FNDATA',body),expected)
            if duplicate: self.assertEqual(self.call('FNDATA',body),expected)
    def test_legacy_cleanup_scope(self):
        target = self.root / 't5_fs'
        for path in ('font/cn.ttf', 'picture/p.jpg', 'role_img/r.gif', 'tmp/record/1.bin'):
            file = target / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(b'legacy')
        keep = ('a100_roles/role.gif', 'a100_album/home.bin', 't5_fs_copy/font.ttf')
        for path in keep:
            file = self.root / path
            file.parent.mkdir(exist_ok=True)
            file.write_bytes(b'keep')
        self.lib.a100_remove_legacy_storage.restype = ctypes.c_bool
        self.assertTrue(self.lib.a100_remove_legacy_storage())
        self.assertFalse(target.exists())
        self.assertEqual((self.root / 'font/cn.ttf').read_bytes(), self.old)
        for path in keep:
            self.assertEqual((self.root / path).read_bytes(), b'keep')

    def test_success_and_lost_ack_retries(self):
        (self.root/'font/old-subdir').mkdir()
        (self.root/'font/old-subdir/old.ttf').write_bytes(b'old-nested')
        (self.root/'font/old.part').write_bytes(b'abandoned')
        self.begin()
        self.assertEqual(self.call('FNBEGIN',str(len(self.data))),('OK','0'))
        self.send(True)
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
        self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
        self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.data)
        self.assertEqual(sorted(p.name for p in (self.root/'font').iterdir()),['cn.ttf'])
        self.assertEqual((self.root/'role_img/keep.gif').read_bytes(),b'keep-role')
    def test_168_byte_boundary_and_oversize_rejection(self):
        self.assertEqual(self.call('FNHELLO'), ('OK', 'A100-FONT/4:168'))
        self.begin()
        first = '000000:' + base64.urlsafe_b64encode(self.data[:168]).decode().rstrip('=')
        self.assertEqual(len(first), 231)
        self.assertEqual(self.call('FNDATA', first), ('OK', '168'))
        self.assertEqual(self.call('FNDATA', first), ('OK', '168'))
        too_large = '0000a8:' + base64.urlsafe_b64encode(self.data[168:337]).decode().rstrip('=')
        self.assertEqual(self.call('FNDATA', too_large), ('ERR', 'BAD_PAYLOAD'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(), self.old)
        for offset in range(168, len(self.data), 168):
            block = self.data[offset:offset+168]
            body = f'{offset:06x}:' + base64.urlsafe_b64encode(block).decode().rstrip('=')
            self.assertEqual(self.call('FNDATA', body), ('OK', str(offset + len(block))))
        self.assertEqual(self.call('FNEND', self.sha), ('OK', self.sha))
        self.assertEqual(self.call('FNCOMMIT', '1234abcd'), ('OK', '1234abcd'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(), self.data)

    def test_reboot_requires_completed_current_receipt(self):
        self.assertEqual(self.call('FNREBOOT','1234abcd'),('ERR','FONT_INCOMPLETE'))
        self.begin()
        self.assertEqual(self.call('FNREBOOT','1234abcd'),('ERR','BUSY'))
        self.send()
        self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
        self.assertEqual(self.call('FNREBOOT','1234abcd'),('ERR','BUSY'))
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual(self.call('FNREBOOT','deadbeef'),('ERR','FONT_INCOMPLETE'))
        self.assertEqual(self.call('FNREBOOT','1234abcd'),('OK','1234abcd'))
        self.assertEqual(self.call('FNREBOOT','bad'),('ERR','BAD_PAYLOAD'))

    def test_corrupt_readback_preserves_old(self):
        self.begin();self.send()
        (self.root/'font.incoming/cn.ttf').write_bytes(b'x'*len(self.data))
        self.assertEqual(self.call('FNEND',self.sha),('ERR','FONT_HASH'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
    def test_offset_abort_and_incomplete(self):
        self.begin()
        self.assertEqual(self.call('FNDATA','00002a:AAEA'),('ERR','FONT_OFFSET'))
        self.assertEqual(self.call('FNEND',self.sha),('ERR','FONT_INCOMPLETE'))
        self.call('FNABORT')
        self.assertFalse((self.root/'font.incoming/cn.ttf').exists())
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
    def test_space_and_mount(self):
        self.lib.space(1)
        self.call('FNSET','1234abcd:1')
        self.call('FNFILE','cn.ttf')
        self.call('FNHASH',self.sha)
        self.assertEqual(self.call('FNBEGIN',str(len(self.data))),('ERR','FONT_NO_SPACE'))
        self.lib.mounted(0)
        self.assertEqual(self.call('FNHASH',self.sha),('ERR','FONT_FS_NOT_READY'))
    def test_io_and_rename_failure_preserve_old(self):
        for io,ren in [(1,0),(0,1)]:
            self.begin();self.lib.faults(io,ren)
            if io:
                block=base64.urlsafe_b64encode(self.data[:42]).decode()
                self.assertEqual(self.call('FNDATA','000000:'+block),('ERR','FONT_IO'))
            else:
                self.send()
                self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
                self.assertEqual(self.call('FNCOMMIT','1234abcd'),('ERR','FONT_IO'))
            self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
            self.lib.faults(0,0)
    def test_stall_offset_abort_and_retry(self):
        full = self.data * 65
        self.data = full[:134904]
        self.sha = hashlib.sha256(full).hexdigest()
        self.assertEqual(self.call('FNSET','1234abcd:1'),('OK','READY'))
        self.assertEqual(self.call('FNFILE','cn.ttf'),('OK','READY'))
        self.assertEqual(self.call('FNHASH',self.sha),('OK','READY'))
        self.assertEqual(self.call('FNBEGIN',str(len(full))),('OK','0'))
        self.send(True)
        staged = self.root/'font.incoming/cn.ttf'
        self.assertEqual(staged.read_bytes(), self.data)
        self.assertEqual(self.call('FNABORT'), ('OK','ABORTED'))
        self.assertFalse(staged.exists())
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
        self.data = full
        self.begin()
        self.send(True)
        self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),full)

    def test_write_error_after_successful_packets(self):
        self.data = self.data * 2
        self.sha = hashlib.sha256(self.data).hexdigest()
        self.begin()
        for pos in range(0,4032,168):
            if pos == 4032-168: self.lib.faults(1,0)
            part = self.data[pos:pos+168]
            body = f'{pos:06x}:' + base64.urlsafe_b64encode(part).decode().rstrip('=')
            expected = ('OK',str(pos+168)) if pos+168 < 4032 else ('ERR','FONT_IO')
            self.assertEqual(self.call('FNDATA',body),expected)
        self.assertFalse((self.root/'font.incoming').exists())
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)

    def test_idle_session_expires(self):
        self.begin();self.lib.advance(120001)
        self.assertEqual(self.call('FNDATA','000000:AAEA'),('ERR','FONT_NO_SESSION'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)

    def test_multi_file_commit_is_a_complete_set(self):
        self.assertEqual(self.call('FNSET','1234abcd:2'),('OK','READY'))
        for name in ('cn.ttf','extra.ttf'):
            self.assertEqual(self.call('FNFILE',name),('OK','READY'))
            self.call('FNHASH',self.sha);self.call('FNBEGIN',str(len(self.data)))
            self.send();self.assertEqual(self.call('FNEND',self.sha),('OK',self.sha))
            self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual(sorted(p.name for p in (self.root/'font').iterdir()),['cn.ttf','extra.ttf'])
        self.assertFalse((self.root/'font.previous').exists())
        self.assertFalse((self.root/'font.incoming').exists())

    def test_incomplete_set_preserves_every_old_file(self):
        self.call('FNSET','1234abcd:2');self.call('FNFILE','cn.ttf')
        self.call('FNHASH',self.sha);self.call('FNBEGIN',str(len(self.data)));self.send()
        self.call('FNEND',self.sha)
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('ERR','FONT_INCOMPLETE'))
        self.assertTrue(self.lib.a100_font_import_active())
        self.call('FNABORT')
        self.assertEqual(sorted(p.name for p in (self.root/'font').iterdir()),['cn.ttf','jp.ttf','kr.ttf'])

    def test_duplicate_set_file_and_metadata_retries(self):
        self.begin()
        self.assertEqual(self.call('FNSET','1234abcd:1'),('OK','READY'))
        self.assertEqual(self.call('FNFILE','cn.ttf'),('OK','READY'))
        self.assertEqual(self.call('FNHASH',self.sha),('OK','READY'))
        self.send();self.call('FNEND',self.sha)
        self.assertEqual(self.call('FNFILE','../bad.ttf'),('ERR','FONT_NAME'))
        self.assertEqual(self.call('FNFILE','nested/name.ttf'),('ERR','FONT_NAME'))
        self.assertEqual(self.call('FNCOMMIT','8765abcd'),('ERR','FONT_INCOMPLETE'))

    def test_reboot_before_commit_discards_only_staging(self):
        self.begin();self.send();self.call('FNEND',self.sha)
        self.lib.setup(str(self.root).encode())
        self.assertTrue(self.lib.a100_font_import_recover())
        self.assertFalse((self.root/'font.incoming').exists())
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)

    def test_recover_all_durable_commit_boundaries(self):
        for phase in range(4):
            with self.subTest(phase=phase):
                self.lib.setup(str(self.root).encode())
                # Recreate a known old set for each recovery scenario.
                import shutil
                for name in ('font','font.incoming','font.previous'):
                    shutil.rmtree(self.root/name,ignore_errors=True)
                (self.root/'font').mkdir();(self.root/'font/cn.ttf').write_bytes(self.old)
                (self.root/'font.incoming').mkdir();(self.root/'font.incoming/cn.ttf').write_bytes(self.data)
                (self.root/'font.commit').write_bytes(b'1234abcd')
                if phase >= 1:(self.root/'font').rename(self.root/'font.previous')
                if phase >= 2:(self.root/'font.incoming').rename(self.root/'font')
                if phase >= 3:shutil.rmtree(self.root/'font.previous')
                self.assertTrue(self.lib.a100_font_import_recover())
                self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.data)
                self.assertFalse((self.root/'font.previous').exists())
                self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))

    def test_failed_switch_can_retry_without_losing_old(self):
        self.begin();self.send();self.call('FNEND',self.sha)
        # Durable intent exists, but the first directory rename cannot complete.
        (self.root/'font.commit').write_bytes(b'1234abcd')
        self.lib.faults(0,1)
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('ERR','FONT_IO'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.old)
        self.lib.faults(0,0)
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('OK','1234abcd'))
        self.assertEqual((self.root/'font/cn.ttf').read_bytes(),self.data)

    def test_stale_commit_retry_cannot_cancel_new_batch(self):
        self.begin();self.send();self.call('FNEND',self.sha)
        self.call('FNCOMMIT','1234abcd')
        self.call('FNSET','8765abcd:1');self.call('FNFILE','cn.ttf')
        self.assertEqual(self.call('FNCOMMIT','1234abcd'),('ERR','BUSY'))
        self.assertTrue(self.lib.a100_font_import_active())
        self.assertEqual(self.call('FNHASH',self.sha),('OK','READY'))

if __name__ == '__main__':
    unittest.main()
