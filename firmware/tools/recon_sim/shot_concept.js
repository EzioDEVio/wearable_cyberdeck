const { chromium } = require('playwright');
(async () => {
  const b = await chromium.launch({ args:['--no-sandbox','--headless=new'] });
  const p = await b.newPage({ viewport:{width:1100,height:900}, deviceScaleFactor:2 });
  await p.goto('file:///home/user/reconui/index.html', { waitUntil:'networkidle' });
  // find the .cap whose text starts with "Drone — C", then its following .device
  const handle = await p.evaluateHandle(() => {
    const caps=[...document.querySelectorAll('.cap')];
    const c=caps.find(e=>e.textContent.trim().startsWith('Drone — C'));
    let n=c; while(n && !n.classList.contains('device')) n=n.nextElementSibling;
    return n;
  });
  const el = handle.asElement();
  await el.scrollIntoViewIfNeeded();
  await p.waitForTimeout(400);
  await el.screenshot({ path:'concept_C.png' });
  console.log('saved concept_C.png');
  await b.close();
})().catch(e=>{console.error(e);process.exit(1)});
