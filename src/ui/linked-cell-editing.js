import {Extension} from '@tiptap/core';
import {Plugin,TextSelection} from '@tiptap/pm/state';
import {cellLinkId} from '../core/linked-cells.js';

function cellLinkMark(marks){
  return marks?.find(m=>m.type.name==='link'&&cellLinkId(m.attrs.href))||null;
}

function sameBlockHasLink(doc,pos,href){
  if(pos<0||pos>doc.content.size)return false;
  const $pos=doc.resolve(pos);
  if(!$pos.parent.isTextblock)return false;
  const before=$pos.nodeBefore,after=$pos.nodeAfter;
  if(before?.isText&&before.marks.some(m=>m.type.name==='link'&&m.attrs.href===href))return true;
  if(after?.isText&&after.marks.some(m=>m.type.name==='link'&&m.attrs.href===href))return true;
  return false;
}

function singleLinkSpan(doc,from,to){
  if(to<=from)return null;
  let link=null,marks=null,covered=from,invalid=false;
  doc.nodesBetween(from,to,(node,pos)=>{
    if(invalid)return false;
    if(!node.isText){
      if(node.isLeaf){invalid=true;return false;}
      return;
    }
    const mark=cellLinkMark(node.marks);
    if(!mark||(link&&mark.attrs.href!==link.attrs.href)||pos>covered){invalid=true;return false;}
    link=mark;
    if(!marks)marks=node.marks;
    covered=Math.min(to,pos+node.nodeSize);
  });
  if(invalid||!link||covered<to)return null;
  return {link,marks};
}

function singlePureDeletion(transactions){
  if(transactions.length!==1)return null;
  const tr=transactions[0];
  let deleted=null,multiple=false;
  for(const map of tr.mapping.maps){
    map.forEach((oldStart,oldEnd,newStart,newEnd)=>{
      if(multiple)return;
      if(newEnd>newStart||deleted){multiple=true;return;}
      if(oldEnd>oldStart)deleted={from:oldStart,to:oldEnd,newPos:newStart};
    });
  }
  return multiple?null:deleted;
}

/** A full-value replacement or 1-char Backspace/Delete must retain its cell
 * binding, unlike ordinary web links where clearing a label removes the
 * non-inclusive mark. */
export const LinkedCellEditing=Extension.create({
  name:'linkedCellEditing',
  addProseMirrorPlugins(){return [new Plugin({
    appendTransaction(transactions,oldState,newState){
      if(!transactions.some(t=>t.docChanged))return null;
      if(transactions.some(t=>t.getMeta('markpad-link-sync')||t.getMeta('markpad-link-mark')||t.getMeta('history$')||t.getMeta('addToHistory')===false))return null;

      const sel=oldState.selection;

      // 1. Non-empty selection inside a single linked cell: either replaced with
      //    new text (re-apply link mark) or deleted to empty (keep \u200b placeholder).
      if(!sel.empty){
        const span=singleLinkSpan(oldState.doc,sel.from,sel.to);
        if(span){
          let from=sel.from,to=sel.to;
          for(const tr of transactions){from=tr.mapping.map(from,-1);to=tr.mapping.map(to,1);}
          if(to>from){
            const text=newState.doc.textBetween(from,to);
            if(text){
              const clean=text.length>1&&text.includes('\u200b')?text.replace(/\u200b/g,''):text;
              let tr=newState.tr;
              if(clean!==text){
                tr=tr.replaceWith(from,to,newState.schema.text(clean,span.marks));
                to=from+clean.length;
              }else{
                tr=tr.addMark(from,to,span.link);
              }
              return tr.ensureMarks([...(newState.storedMarks||[]).filter(m=>m.type.name!=='link'),span.link]).setMeta('markpad-link-mark',true);
            }
          }else if(to===from){
            const oldText=oldState.doc.textBetween(sel.from,sel.to);
            if(oldText&&oldText!=='\u200b'&&!sameBlockHasLink(newState.doc,from,span.link.attrs.href)){
              const $at=newState.doc.resolve(from);
              if($at.parent.isTextblock){
                const tr=newState.tr.insert(from,newState.schema.text('\u200b',span.marks));
                tr.setSelection(TextSelection.create(tr.doc,from+1));
                tr.ensureMarks(span.marks);
                return tr.setMeta('markpad-link-mark',true);
              }
            }
          }
        }
        return null;
      }

      // 2. Collapsed caret Backspace/Delete removing the last character of a linked cell.
      if(newState.doc.content.size<oldState.doc.content.size){
        const del=singlePureDeletion(transactions);
        if(del&&(del.to===sel.from||del.from===sel.from)){
          const span=singleLinkSpan(oldState.doc,del.from,del.to);
          if(span){
            const oldText=oldState.doc.textBetween(del.from,del.to);
            if(oldText&&oldText!=='\u200b'&&!sameBlockHasLink(newState.doc,del.newPos,span.link.attrs.href)){
              const $at=newState.doc.resolve(del.newPos);
              if($at.parent.isTextblock){
                const tr=newState.tr.insert(del.newPos,newState.schema.text('\u200b',span.marks));
                tr.setSelection(TextSelection.create(tr.doc,del.newPos+1));
                tr.ensureMarks(span.marks);
                return tr.setMeta('markpad-link-mark',true);
              }
            }
          }
        }
        return null;
      }

      // 3. Typing into or immediately adjacent to an empty \u200b linked cell:
      //    keep the link mark and strip the redundant \u200b placeholder.
      if(newState.doc.content.size>oldState.doc.content.size){
        const $old=oldState.doc.resolve(sel.from);
        const $new=newState.selection.$from;
        if($old.parent.isTextblock&&$new.parent.isTextblock){
          // Case 3a: typed right after/before an empty \u200b linked cell without inheriting non-inclusive link mark.
          const prevNode=$old.nodeBefore,nextNode=$old.nodeAfter;
          let from=sel.from,to=sel.from;
          for(const tr of transactions){from=tr.mapping.map(from,-1);to=tr.mapping.map(to,1);}
          if(to>from){
            const inserted=newState.doc.textBetween(from,to);
            const clean=inserted.replace(/\u200b/g,'');
            if(clean){
              if(prevNode?.isText&&prevNode.text==='\u200b'&&cellLinkMark(prevNode.marks)){
                const zwStart=from-1;
                if(zwStart>=$new.start()&&newState.doc.textBetween(zwStart,from)==='\u200b'){
                  const tr=newState.tr.replaceWith(zwStart,to,newState.schema.text(clean,prevNode.marks));
                  tr.setSelection(TextSelection.create(tr.doc,zwStart+clean.length));
                  tr.ensureMarks(prevNode.marks);
                  return tr.setMeta('markpad-link-mark',true);
                }
              }
              if(nextNode?.isText&&nextNode.text==='\u200b'&&cellLinkMark(nextNode.marks)){
                const zwEnd=to+1;
                if(zwEnd<=$new.end()&&newState.doc.textBetween(to,zwEnd)==='\u200b'){
                  const tr=newState.tr.replaceWith(from,zwEnd,newState.schema.text(clean,nextNode.marks));
                  tr.setSelection(TextSelection.create(tr.doc,from+clean.length));
                  tr.ensureMarks(nextNode.marks);
                  return tr.setMeta('markpad-link-mark',true);
                }
              }
            }
          }

          // Case 3b: typed inside a linked text node that still contains \u200b alongside real chars.
          const blockStart=$new.start();
          let tr=null;
          const deletions=[];
          $new.parent.forEach((child,offset)=>{
            if(!child.isText||child.text.length<=1||!child.text.includes('\u200b')||!cellLinkMark(child.marks))return;
            for(let i=0;i<child.text.length;i++){
              if(child.text.charCodeAt(i)===0x200b)deletions.push(blockStart+offset+i);
            }
          });
          if(deletions.length){
            tr=newState.tr;
            for(let i=deletions.length-1;i>=0;i--)tr=tr.delete(deletions[i],deletions[i]+1);
            return tr.setMeta('markpad-link-mark',true);
          }
        }
      }

      return null;
    }
  })];}
});
