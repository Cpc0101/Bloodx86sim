// Compile with the public guest headers. Only the current verified image
// may be started. The input file and pipe belong to the guest task.
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#define MUST(test) do { if (!(test)) return __LINE__; } while (0)
int main(int argc, char **argv) {
    char text[5];
    if (argc==2) {
        MUST(read(STDIN_FILENO,text,sizeof text)==sizeof text);
        MUST(text[0]=='p' && text[4]=='\n');
        text[0]='P';
        MUST(write(STDOUT_FILENO,text,sizeof text)==sizeof text);
        return 0;
    }
    const char *path="/tmp/spawn-app.txt";
    int f=open(path,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0600);
    MUST(f>=0 && write(f,"ping\n",5)==5 && !close(f));
    int ends[2];
    MUST(!pipe(ends));
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    MUST(!posix_spawn_file_actions_init(&actions));
    MUST(!posix_spawn_file_actions_addopen(&actions,STDIN_FILENO,path,O_RDONLY,0));
    MUST(!posix_spawn_file_actions_adddup2(&actions,ends[1],STDOUT_FILENO));
    MUST(!posix_spawnattr_init(&attr));
    MUST(!posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT));
    char *args[]={argv[0],"echo",NULL};
    pid_t pid;
    MUST(!posix_spawn(&pid,argv[0],&actions,&attr,args,NULL));
    MUST(!posix_spawn_file_actions_destroy(&actions));
    MUST(!posix_spawnattr_destroy(&attr));
    MUST(!close(ends[1]));
    MUST(read(ends[0],text,sizeof text)==sizeof text);
    MUST(!read(ends[0],text,1) && !close(ends[0]));
    int status;
    MUST(waitpid(pid,&status,0)==pid && WIFEXITED(status) && !WEXITSTATUS(status));
    MUST(!unlink(path) && open(path,O_RDONLY)<0 && errno==ENOENT);
    MUST(write(STDOUT_FILENO,text,sizeof text)==sizeof text);
    return 0;
}
