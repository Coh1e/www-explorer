#include "dom.h"
#include <stdlib.h>
#include <string.h>

// Fixed application roots, held by the browser GC. No object IDs or refcounts.
static Js resources[0];
void dom_init(void)
{
    if (__builtin_wasm_table_grow(resources,NIL,RESOURCE_COUNT)<0) abort();
}
Js resource(enum Resource slot) { return __builtin_wasm_table_get(resources,slot); }
void retain(enum Resource slot,Js value) { __builtin_wasm_table_set(resources,slot,value); }
EM_JS(bool,present,(Js value),{ return value != null; })

// UTF-8 copies are the only temporaries owned by C. Erase form contents
// before returning their storage, including on nested event dispatch.
static char **strings;
static size_t used,capacity;
size_t scope(void) { return used; }
void unwind(size_t mark)
{
    while (used>mark) {
        char *s=strings[--used];
        for (volatile char *p=s;*p;p++) *p=0;
        free(s);
    }
}
EM_JS(char *,utf8_copy,(Js value),{ return stringToNewUTF8(value); })
const char *string(Js value)
{
    if (!present(value)) return "";
    if (used==capacity) {
        capacity=capacity ? capacity*2:32;
        char **next=realloc(strings,capacity*sizeof *strings);
        if (!next) abort();
        strings=next;
    }
    char *s=utf8_copy(value);
    if (!s) abort();
    strings[used++]=s;
    return s;
}

EMSCRIPTEN_KEEPALIVE void dispatch(Handler fn,int id,Js event)
{
    size_t mark=scope();
    fn(event,id);
    unwind(mark);
}
EM_JS(void,on_event,(Js target,const char *name,Handler fn,int id),{
    target.addEventListener(UTF8ToString(name), event => _dispatch(fn,id,event));
})

EMSCRIPTEN_KEEPALIVE void settled(Callback done,void *context,Js result,int failed)
{
    size_t mark=scope();
    done(result,failed!=0,context);
    unwind(mark);
}
EM_JS(void,then,(Js promise,Callback done,void *context),{
    Promise.resolve(promise).then(
        value => _settled(done,context,value,0),
        error => _settled(done,context,error,1));
})

EM_JS(Js,document_node,(void),{ return globalThis.document; })
EM_JS(Js,body,(void),{ return document.body; })
EM_JS(Js,element,(Js parent,const char *tag,const char *text),{
    const node=document.createElement(UTF8ToString(tag));
    if (text) node.textContent=UTF8ToString(text);
    if (parent) parent.appendChild(node);
    return node;
})
EM_JS(void,style,(Js node,const char *property,const char *value),{
    node.style[UTF8ToString(property)]=UTF8ToString(value);
})
EM_JS(void,attr,(Js node,const char *property,const char *value),{
    node.setAttribute(UTF8ToString(property),UTF8ToString(value));
})
EM_JS(void,set_text,(Js node,const char *text),{ node.textContent=UTF8ToString(text); })
EM_JS(void,set_value_text,(Js node,const char *text),{ node.value=UTF8ToString(text); })
EM_JS(Js,input_value,(Js node),{ return node.value; })
EM_JS(Js,event_target,(Js event),{ return event.target; })
EM_JS(Js,query_node,(Js node,const char *selector),{ return node.querySelector(UTF8ToString(selector)); })
EM_JS(void,focus_node,(Js node),{ node.focus(); })
EM_JS(void,click_node,(Js node),{ node.click(); })

// The async boundary also converts synchronous browser exceptions into
// rejections. No C strings or views into growing WASM memory survive an await.
EM_JS(Js,child_handle,(Js dir,const char *name,bool folder,bool create),{
    try {
        const path=UTF8ToString(name);
        return folder ? dir.getDirectoryHandle(path,{create:!!create}) : dir.getFileHandle(path,{create:!!create});
    } catch(e) { return Promise.reject(e); }
})
EM_JS(Js,get_file,(Js handle),{ try { return handle.getFile(); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,array_buffer,(Js file),{ try { return file.arrayBuffer(); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,exclusive,(Js file),{ try { return file.createWritable({mode:"exclusive"}); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,write_data,(Js stream,Js data),{ try { return stream.write(data); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,close_stream,(Js stream),{ try { return stream.close(); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,abort_stream,(Js stream),{ try { return stream.abort(); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,directory_entries,(Js dir),{ try { return dir.values(); } catch(e) { return {next:()=>Promise.reject(e)}; } })
EM_JS(Js,next_entry,(Js iterator),{ try { return iterator.next(); } catch(e) { return Promise.reject(e); } })
EM_JS(Js,file_name,(Js file),{ return file.name; })
EM_JS(double,file_size,(Js file),{ return file.size; })
EM_JS(double,modified,(Js file),{ return file.lastModified; })
EM_JS(double,byte_length,(Js buffer),{ return buffer.byteLength; })
EM_JS(void,copy_bytes,(void *dst,Js buffer),{ HEAPU8.set(new Uint8Array(buffer),dst); })
EM_JS(Js,snapshot_bytes,(const void *data,size_t length),{ return HEAPU8.slice(data,data+length); })

EM_JS(Js,worker_packet,(int kind),{ return {kind:kind}; })
EM_JS(Js,packet_data,(Js event),{ return event.data; })
EM_JS(int,packet_kind,(Js packet),{ return packet.kind; })
EM_JS(Js,packet_path,(Js packet),{ return packet.path; })
EM_JS(Js,packet_items,(Js packet),{ return packet.items; })
EM_JS(Js,packet_root,(Js packet),{ return packet.root; })
EM_JS(Js,packet_title,(Js packet),{ return packet.title; })
EM_JS(Js,packet_author,(Js packet),{ return packet.author; })
EM_JS(Js,row_handle,(Js row),{ return row.handle; })
EM_JS(bool,row_folder,(Js row),{ return !!row.folder; })
EM_JS(int,list_length,(Js list),{ return list.length; })
EM_JS(Js,list_item,(Js list,int index),{ return list[index]; })
