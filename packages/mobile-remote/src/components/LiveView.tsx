import { useEffect, useRef } from 'react';
import { StyleSheet, View, type ViewStyle } from 'react-native';
import { WebView } from 'react-native-webview';

/**
 * MJPEG live view. React Native's Image can't play multipart/x-mixed-replace on iOS, but
 * WebKit's <img> can; the page retries whenever the stream ends (camera app paused, Wi-Fi hiccup).
 * A spinner sits behind the picture until the first frame covers it.
 * {@code rotation} turns the (always landscape) frames upright when the camera is held sideways.
 * {@code look} (mock camera only) paints an approximate recipe over the fixed mock frames; it's
 * pushed into the page, so changing it doesn't reload the stream.
 */
export function LiveView({ url, rotation, style, look }: { url: string; rotation: number; style?: ViewStyle; look?: { filter: string; overlay: string } | null }) {
  const web = useRef<WebView>(null);
  const lookJs = `setLook(${JSON.stringify(look ?? null)});true;`;
  useEffect(() => {
    web.current?.injectJavaScript(lookJs);
  }, [lookJs]);
  const sideways = rotation === 90 || rotation === 270;
  // Sideways, the image is laid out with swapped dimensions and then turned into place
  const imageCss = sideways
    ? `position:absolute;top:50%;left:50%;width:100vh;height:100vw;transform:translate(-50%,-50%) rotate(${rotation}deg)`
    : `width:100%;height:100%;transform:rotate(${rotation}deg)`;
  const html = `<!doctype html><html><head>
<meta name="viewport" content="width=device-width,initial-scale=1,user-scalable=no">
<style>html,body{margin:0;height:100%;background:#000;overflow:hidden}
img{object-fit:contain;display:block;position:relative;z-index:1;${imageCss}}
#t{position:fixed;inset:0;z-index:2;pointer-events:none;mix-blend-mode:soft-light;display:none}
#w{position:fixed;top:50%;left:50%;width:22px;height:22px;margin:-11px;border-radius:50%;border:2.5px solid rgba(235,235,245,.18);border-top-color:rgba(235,235,245,.6);animation:r .9s linear infinite}
@keyframes r{to{transform:rotate(360deg)}}</style></head>
<body><div id="w"></div><img id="v"><div id="t"></div><script>
var img=document.getElementById('v'),tint=document.getElementById('t');
function setLook(l){img.style.filter=l?l.filter:'';tint.style.display=l?'block':'none';if(l)tint.style.background=l.overlay;}
function connect(){img.src=${JSON.stringify(url)}+'?t='+Date.now();}
img.onerror=function(){setTimeout(connect,1000);};
connect();
</script></body></html>`;
  return (
    <View style={[styles.frame, style]}>
      <WebView
        key={`${url}#${rotation}`}
        ref={web}
        onLoadEnd={() => web.current?.injectJavaScript(lookJs)}
        originWhitelist={['*']}
        source={{ html, baseUrl: '' }}
        style={styles.web}
        scrollEnabled={false}
        bounces={false}
        allowsInlineMediaPlayback
        accessibilityLabel="라이브뷰"
      />
    </View>
  );
}

const styles = StyleSheet.create({
  frame: { backgroundColor: '#000', overflow: 'hidden' },
  web: { flex: 1, backgroundColor: '#000' },
});
