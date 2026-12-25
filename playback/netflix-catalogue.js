// The profile picker and the catalogue share /browse. Check only for
// navigation controls. The host receives no page text or profile data.
(()=>{
  if(location.origin!=="https://www.netflix.com" ||
     !/^\/(?:[a-z]{2}\/)?browse(?:\/|$)/.test(location.pathname) ||
     document.readyState!=="complete") return false;
  if(!document.querySelector('nav,[role="navigation"],[data-uia*="navigation" i]')) return false;
  const links=document.querySelectorAll('a[href*="/browse/my-list"],a[href*="/browse/genre/"]');
  for(const link of links) {
    if(link.getClientRects().length && (!link.checkVisibility ||
       link.checkVisibility({opacityProperty:true,visibilityProperty:true}))) return true;
  }
  return false;
})()
