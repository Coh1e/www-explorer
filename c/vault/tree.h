#ifndef EXPLORER_VAULT_TREE_H
#define EXPLORER_VAULT_TREE_H
#include "internal.h"
#include <libxml/parser.h>
#include <libxml/hash.h>
#define X(s) ((const xmlChar *)(s))
static inline bool tag(const xmlNode *node,const char *name)
{
    return node && node->type==XML_ELEMENT_NODE && !node->ns && xmlStrEqual(node->name,X(name));
}
static inline xmlNode *child(xmlNode *parent,const char *name)
{
    if (parent) for (xmlNode *p=parent->children;p;p=p->next) if (tag(p,name)) return p;
    return NULL;
}
static inline const char *text(const xmlNode *node)
{
    return node && node->children && node->children->content ? (const char *)node->children->content : "";
}
static inline const char *value(xmlNode *parent,const char *name)
{
    return text(child(parent,name));
}
static inline void discard(xmlNode *node)
{
    if (node) { xmlUnlinkNode(node); xmlFreeNode(node); }
}
static inline int replace(xmlNode *node,const char *s)
{
    if (!node || !s || !xmlCheckUTF8(X(s))) return V_FORMAT;
    if (!*s) return xmlNodeSetContent(node,NULL) ? V_MEMORY:V_OK;
    // Setting element content parses entity references. Attach literal text.
    xmlNode *literal=xmlNewDocText(node->doc,X(s));
    if (!literal) return V_MEMORY;
    if (xmlNodeSetContent(node,NULL) || !xmlAddChild(node,literal)) {
        xmlFreeNode(literal); return V_MEMORY;
    }
    return V_OK;
}
static inline int set_value(xmlNode *parent,const char *name,const char *s)
{
    xmlNode *node=child(parent,name);
    if (!node) node=xmlNewChild(parent,NULL,X(name),NULL);
    return node ? replace(node,s) : V_MEMORY;
}
static inline xmlNode *root_node(Vault *v) { return child(xmlDocGetRootElement(v->doc),"Root"); }
static inline xmlNode *root_group(Vault *v) { return child(root_node(v),"Group"); }
static inline xmlNode *meta(Vault *v) { return child(xmlDocGetRootElement(v->doc),"Meta"); }
int date_encode(uint64_t seconds,char encoded[13]);
#endif
