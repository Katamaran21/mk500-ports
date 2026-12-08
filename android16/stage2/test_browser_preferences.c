/* Preference preservation regression cases. SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <string.h>
#define MK500_BROWSER_XML_TEST
#include "gui_browser.h"

int main(void)
{
    const char *inputs[]={
        "<map>\n<boolean name=\"fix_picasa\" value=\"false\" />\n</map>\n",
        "<map><string name=\"homepage\">https://example.com/?a=1&amp;b=2</string><boolean name=\"login_initialized\" value=\"false\" /></map>",
        "<map><boolean value='false' name='login_initialized' /></map>",
        "<map><boolean name=\"login_initialized\" value=\"true\" /></map>",
        "<map><boolean name=\"login_initialized\" value=\"true\" /><boolean name=\"login_initialized\" value=\"false\" /></map>",
        "<map><string name=\"login_initialized\">false</string></map>",
        "<map><boolean name=\"login_initialized\" value=\"no\" /></map>",
        "<map><string name=\"homepage\">unfinished",
        "<map></map></map>"
    };
    const int expected[]={1,1,1,0,-22,-22,-22,-22,-22};
    char xml[1024],edited[1200],again[1200];int i,first,last,result,a,b;
    for(i=0;i<9;i++) {
        strcpy(xml,inputs[i]);result=browser_login_span(xml,&first,&last);
        if(result!=expected[i] || strcmp(xml,inputs[i])) return 1;
        if(result!=1) continue;
        memcpy(edited,xml,first);strcpy(edited+first,browser_login_entry);
        strcpy(edited+first+strlen(browser_login_entry),xml+last);
        if(memcmp(edited,xml,first) || strcmp(edited+first+strlen(browser_login_entry),xml+last)) return 2;
        if(i==0 && !strstr(edited,"<boolean name=\"fix_picasa\" value=\"false\" />")) return 3;
        if(i==1 && !strstr(edited,"https://example.com/?a=1&amp;b=2")) return 4;
        strcpy(again,edited);
        if(browser_login_span(again,&a,&b)!=0 || strcmp(again,edited)) return 5;
    }
    puts("PASS: 9 Browser preference cases; unrelated values preserved; idempotent migration");
    return 0;
}
