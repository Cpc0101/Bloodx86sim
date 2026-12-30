// Darwin file actions are evaluated in order with the child descriptor
// table. A path is copied by addopen and the file is opened at spawn time.
typedef unsigned long size_t;
typedef void *handle;
extern int posix_spawn(int *,const char *,handle *,handle *,char **,char **);
extern int posix_spawnattr_init(handle *),posix_spawnattr_setflags(handle *,short),posix_spawnattr_destroy(handle *);
extern int posix_spawn_file_actions_init(handle *),posix_spawn_file_actions_destroy(handle *);
extern int posix_spawn_file_actions_addopen(handle *,int,const char *,int,unsigned short);
extern int posix_spawn_file_actions_adddup2(handle *,int,int),posix_spawn_file_actions_addclose(handle *,int);
extern int posix_spawn_file_actions_addinherit_np(handle *,int);
extern int close(int),open(const char *,int,...),dup(int),pipe(int *),fcntl(int,int,...),*__error(void);
extern int waitpid(int,int *,int),strcmp(const char *,const char *);
extern long read(int,void *,size_t),pread(int,void *,size_t,long),write(int,const void *,size_t);
extern void *fopen(const char *,const char *),*fdopen(int,const char *);
extern int fileno(void *),fclose(void *),fputs(const char *,void *);
extern size_t fread(void *,size_t,size_t,void *);
extern void rewind(void *);
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

int main(int argc,char **argv) {
    char b[16]={0};
    if (argc==3) {
        CHECK(!fcntl(0,1) && !fcntl(1,1) && !fcntl(9,1));
        CHECK(fcntl(2,1)<0 && *__error()==9);
        CHECK(fcntl(20,1)<0 && *__error()==9);
        CHECK(read(0,b,2)==2 && read(12,b+2,3)==3 && !strcmp(b,"input"));
        CHECK(write(1,"A",1)==1 && write(10,"B",1)==1);
        CHECK(read(9,b,3)==2 && b[0]=='A' && b[1]=='B');
        CHECK(write(3,"open ok\n",8)==8);
        return 0;
    }
    CHECK(!close(0));
    CHECK(dup(1)==0 && !close(0));
    int pair[2];
    CHECK(!pipe(pair) && pair[0]==0 && pair[1]==3);
    CHECK(write(3,"x",1)==1 && read(0,b,1)==1 && b[0]=='x');
    CHECK(!close(0) && !close(3));
    void *f=fopen("/tmp/zero","w+");
    CHECK(f && fileno(f)==0 && fputs("data",f)>=0);
    rewind(f);
    CHECK(fread(b,1,4,f)==4 && !strcmp(b,"data") && !fclose(f));
    CHECK(open("/dev/null",1)==0);
    f=fdopen(0,"w");
    CHECK(f && !fileno(f) && fputs("discard",f)>=0 && !fclose(f));
    CHECK(!open("/dev/null",0));
    CHECK(dup(1)==3);
    int seed=open("/tmp/input",0x602,0600);
    CHECK(seed==4 && write(seed,"input",5)==5);
    handle attr=0,actions=0;
    int child=-1;
    char *args[]={argv[0],"child","ready",0};
    CHECK(!posix_spawnattr_init(&attr) && !posix_spawnattr_setflags(&attr,0x40));
    CHECK(!posix_spawn_file_actions_init(&actions));
    CHECK(posix_spawn_file_actions_addopen(&actions,-1,"/dev/null",0,0)==9);
    CHECK(posix_spawn_file_actions_addopen(&actions,7,(const char *)1,0,0)==14);
    CHECK(!posix_spawn_file_actions_addopen(&actions,1,"/tmp/abort",0x601,0600));
    CHECK(!posix_spawn_file_actions_addopen(&actions,31,"/tmp/input",0x401,0));
    CHECK(!posix_spawn_file_actions_adddup2(&actions,241,0));
    CHECK(posix_spawn(&child,argv[0],&actions,&attr,args,0)==9 && child==-1);
    CHECK(open("/tmp/abort",0)<0 && *__error()==2);
    CHECK(pread(seed,b,5,0)==5 && !strcmp(b,"input"));
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    CHECK(!posix_spawn_file_actions_init(&actions));
    CHECK(!posix_spawn_file_actions_addopen(&actions,1,argv[0],0x401,0));
    CHECK(posix_spawn(&child,argv[0],&actions,&attr,args,0)==13 && child==-1);
    CHECK(!posix_spawn_file_actions_destroy(&actions));
    CHECK(!posix_spawn_file_actions_init(&actions));
    CHECK(!posix_spawnattr_setflags(&attr,0x4000 | (argc==2?0x40:0)));
    CHECK(!posix_spawn_file_actions_addinherit_np(&actions,3));
    CHECK(!posix_spawn_file_actions_addclose(&actions,0));
    char path[]="/tmp/input";
    CHECK(!posix_spawn_file_actions_addopen(&actions,0,path,0,0));
    path[5]='x';
    CHECK(!posix_spawn_file_actions_adddup2(&actions,0,12));
    CHECK(!posix_spawn_file_actions_addopen(&actions,20,"/tmp/out",0x602,0600));
    CHECK(!posix_spawn_file_actions_adddup2(&actions,20,1));
    CHECK(!posix_spawn_file_actions_adddup2(&actions,1,10));
    CHECK(!posix_spawn_file_actions_addclose(&actions,20));
    CHECK(!posix_spawn_file_actions_addopen(&actions,9,"/tmp/out",0,0));
    CHECK(!posix_spawn(&child,argv[0],&actions,&attr,args,0));
    int status=-1;
    CHECK(argc==1 && child>0 && waitpid(child,&status,0)==child && status==0);
    CHECK(!fcntl(1,1) && !fcntl(2,1) && fcntl(12,1)<0 && *__error()==9);
    CHECK(!posix_spawn_file_actions_destroy(&actions) && !posix_spawnattr_destroy(&attr));
    return 0;
}
