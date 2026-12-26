/* Markdown parsing runs off the UI thread. Never reads files or runs content as code. */
import {htmlSourceExtensions} from './ui/html-source.js';
import {configureMarkdownTabs} from './core/code-indent.js';
import {createMarkpadStarterKit,createSafeImage,isAllowedLinkUri,configureMarkdownEscapes,parseMarkdownChunked} from './ui/markdown-extensions.js';
importScripts('editor-runtime.js');
const {MarkdownManager,Node,StarterKit,TableKit,TaskList,TaskItem,Image}=globalThis.MarkpadVendor;
configureMarkdownTabs(MarkdownManager);
configureMarkdownEscapes(MarkdownManager);
const MarkpadStarterKit=createMarkpadStarterKit(StarterKit);
const SafeImage=createSafeImage(Image);
const manager=new MarkdownManager({extensions:[
  MarkpadStarterKit.configure({underline:true,link:{openOnClick:false,autolink:false,markdownLinks:true,defaultProtocol:'https',isAllowedUri:isAllowedLinkUri}}),
  TableKit.configure({table:{resizable:false}}),TaskList,TaskItem.configure({nested:true}),SafeImage,
  ...htmlSourceExtensions(Node,MarkdownManager)
],markedOptions:{gfm:true},indentation:{style:'space',size:2}});
self.onmessage=({data})=>{
 const {id,source}=data;
 try{const start=performance.now();const doc=parseMarkdownChunked(manager,source);self.postMessage({id,doc,parseMs:performance.now()-start});}
 catch(error){self.postMessage({id,error:String(error.message||error)});}
};
