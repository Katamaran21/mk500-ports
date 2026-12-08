/* Donut Browser first-run compatibility. SPDX-License-Identifier: GPL-2.0 */
static const char browser_login_entry[]="<boolean name=\"login_initialized\" value=\"true\" />\n";

static char *browser_find(char *text,const char *needle)
{
    int i,j;
    for(i=0;text[i];i++) {
        for(j=0;needle[j] && text[i+j]==needle[j];j++) {}
        if(!needle[j]) return text+i;
    }
    return 0;
}

/* Return one splice, retaining every byte belonging to other preferences.
 * Refuse duplicate keys, a different key type or incomplete XML. */
static int browser_login_span(char *xml,int *first,int *last)
{
    char *map,*close,*tag,*end;char saved;int found=0,initialized=0;
    map=browser_find(xml,"<map>");close=browser_find(xml,"</map>");
    if(!map || !close || close<map || browser_find(close+6,"</map>")) return -22;
    *first=*last=close-xml;
    tag=map+5;
    while((tag=browser_find(tag,"<")) && tag<close) {
        end=browser_find(tag,">");if(!end || end>=close) return -22;
        saved=end[1];end[1]=0;
        if(browser_find(tag,"name=\"login_initialized\"") || browser_find(tag,"name='login_initialized'")) {
            if(found++ || tag[1]!='b' || !browser_find(tag,"<boolean ") ||
               !browser_find(tag,"/>")) {end[1]=saved;return -22;}
            if(browser_find(tag,"value=\"true\"") || browser_find(tag,"value='true'")) initialized=1;
            else if(!browser_find(tag,"value=\"false\"") && !browser_find(tag,"value='false'")) {end[1]=saved;return -22;}
            *first=tag-xml;*last=end+1-xml;
        }
        end[1]=saved;tag=end+1;
    }
    return initialized?0:1;
}

#ifndef MK500_BROWSER_XML_TEST
#define BROWSER_DATA "/data/data/com.android.browser"
#define BROWSER_PREFS BROWSER_DATA "/shared_prefs"
#define BROWSER_XML BROWSER_PREFS "/com.android.browser_preferences.xml"
static int browser_login_prepare(void)
{
    struct stat64 app,st;const char *source=BROWSER_XML;int result,fd,n,first,last;
    /* PackageManager creates the app directory with its assigned UID. Never
     * invent an application UID or touch an already running Browser. */
    result=sc(__NR_lstat64,(long)BROWSER_DATA,(long)&app,0,0,0,0);
    if(result) return result;
    if(!S_ISDIR(app.st_mode) || app.st_uid<10000) return -22;
    if(java_process("com.android.browser")>1) return -16;
    result=sc(__NR_lstat64,(long)BROWSER_PREFS,(long)&st,0,0,0,0);
    if(result==-2) {
        result=sc(__NR_mkdir,(long)BROWSER_PREFS,0771,0,0,0,0);if(result) return result;
        result=sc(__NR_chown32,(long)BROWSER_PREFS,app.st_uid,app.st_gid,0,0,0);if(result) return result;
    } else if(result || !S_ISDIR(st.st_mode)) return result?result:-22;
    /* Donut's SharedPreferences restores .bak before reading its XML. */
    result=sc(__NR_lstat64,(long)BROWSER_XML ".bak",(long)&st,0,0,0,0);
    if(!result) source=BROWSER_XML ".bak";
    else if(result==-2) result=sc(__NR_lstat64,(long)BROWSER_XML,(long)&st,0,0,0,0);
    if(result==-2) {
        copy(capture,"<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n</map>\n");
        n=length(capture);
    } else {
        if(result) return result;
        if(!S_ISREG(st.st_mode) || st.st_size<=0 || st.st_size>(int)sizeof(capture)-256) return -22;
        fd=open_file(source,O_RDONLY|O_NOFOLLOW);if(fd<0) return fd;
        n=read_file(fd,capture,st.st_size);close_file(fd);
        if(n!=st.st_size) return -5;
        capture[n]=0;
    }
    result=browser_login_span(capture,&first,&last);if(result<=0) return result;
    /* A stale temporary from an interrupted earlier migration is expendable;
     * the original XML/.bak remain untouched until the atomic rename. */
    sc(__NR_unlink,(long)BROWSER_XML ".mk500-new",0,0,0,0,0);
    fd=open_file(BROWSER_XML ".mk500-new",O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW);
    if(fd<0) return fd;
    result=write_all(fd,capture,first);
    if(!result) result=write_all(fd,browser_login_entry,sizeof(browser_login_entry)-1);
    if(!result) result=write_all(fd,capture+last,n-last);
    if(!result) result=sc(__NR_fchown32,fd,app.st_uid,app.st_gid,0,0,0);
    if(!result) result=sc(__NR_fchmod,fd,0660,0,0,0,0);
    if(!result) result=sc(__NR_fsync,fd,0,0,0,0,0);
    close_file(fd);
    if(!result) result=sc(__NR_rename,(long)BROWSER_XML ".mk500-new",(long)BROWSER_XML,0,0,0,0);
    if(!result) {
        sc(__NR_unlink,(long)BROWSER_XML ".bak",0,0,0,0,0);
        fd=open_file(BROWSER_PREFS,O_RDONLY|O_DIRECTORY);
        if(fd<0) return fd;
        result=sc(__NR_fsync,fd,0,0,0,0,0);close_file(fd);
    }
    if(result) {sc(__NR_unlink,(long)BROWSER_XML ".mk500-new",0,0,0,0,0);return result;}
    return 1;
}

static void gui_browser_prepare(void)
{
    static int ready,last_error;int result;
    if(ready) return;
    result=browser_login_prepare();
    if(result>=0) {
        ready=1;
        trace(result?"Browser_first_run_login=initialized; SDK has no GoogleLoginService\n":
                     "Browser_first_run_login=already initialized\n");
    } else if(result!=-2 && result!=last_error) {
        last_error=result;trace_value("Browser_first_run_login_error=",result);
    }
}
#endif
