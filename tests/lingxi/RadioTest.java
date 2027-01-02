import com.miwear.server.*;
import android.os.*;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.content.*;
import static android.bluetooth.BluetoothManager.*;
import java.util.*;
import java.lang.reflect.*;
class RadioTest {
 static void comparison() throws Exception {
  android.provider.Settings.values.put("provision",0);
  Class<?> type=Class.forName("com.miwear.server.WizardPairing");
  Constructor<?> constructor=type.getDeclaredConstructor();
  constructor.setAccessible(true);
  Object gate=constructor.newInstance();
  Method open=type.getDeclaredMethod("open"), request=type.getDeclaredMethod("request",Intent.class);
  Method bond=type.getDeclaredMethod("bond",BluetoothDevice.class,int.class,boolean.class,Runnable.class);
  for(Method m:new Method[]{open,request,bond})m.setAccessible(true);
  Intent i=new Intent();
  request.invoke(gate,i); assert android.app.AlertDialog.shown==null;
  open.invoke(gate);
  i.variant=0;request.invoke(gate,i); assert android.app.AlertDialog.shown==null;
  i.variant=2;request.invoke(gate,i);
  android.app.AlertDialog dialog=android.app.AlertDialog.shown;
  assert dialog.message.contains("000042") && i.peer.answer==0;
  dialog.no.click(dialog,0);assert i.peer.answer==-1;
  dialog.yes.click(dialog,0);assert i.peer.answer==-1;
  request.invoke(gate,i);dialog=android.app.AlertDialog.shown;
  dialog.yes.click(dialog,0);assert i.peer.answer==1;
  int[] count={0}; Runnable success=()->count[0]++;
  bond.invoke(gate,new BluetoothDevice(),12,false,success);assert count[0]==0;
  bond.invoke(gate,i.peer,12,false,success);assert count[0]==1;
  bond.invoke(gate,i.peer,12,false,success);assert count[0]==1;
  android.provider.Settings.values.clear();
  android.provider.Settings.strings.put("mcu.persist.system.pid","12345");
  assert McuSettingsStore.getWatchPid()==12345;
  android.provider.Settings.strings.clear();
 }
 static Handler h=new Handler(null);
 static PairingBeaconHandler p=new PairingBeaconHandler(null,h);
 static Object field(String name)throws Exception{Field f=p.getClass().getDeclaredField(name);f.setAccessible(true);return f.get(p);}
 static Object read(Object obj,String name)throws Exception{
  Field f=obj.getClass().getDeclaredField(name);
  f.setAccessible(true);
  return f.get(obj);
 }
 static void state(int value){BluetoothAdapter.on=value==12;Intent i=new Intent();i.state=value;Context.receiver.onReceive(new Context(),i);}
 static void finish(){
  for(int i=0;i<3;i++){
   assert g.list.size()==i+1;
   assert BluetoothLeAdvertiser.cb==null;
   assert g.list.get(i).getUuid().toString().startsWith(new String[]{"0000fdab","0000180a","0000180f"}[i]);
   cb.onServiceAdded(0,g.list.get(i));
  }
  BluetoothLeAdvertiser.cb.onStartSuccess(null);
  assert h.waiting.size()==0;
 }
 static void tick(){h.waiting.remove(0).run();}
 public static void main(String[]args)throws Exception{
  comparison();
  BluetoothAdapter.on=false;
  p.ensureInitialized();
  assert g==null;
  state(12);
  String sample="https://watch.iot.mi.com/download-apps-v3.html?mac=AC1234567890"
          +"&name=Xiaomi+Watch+6+eSIM&redir=34487&region=cn";
  assert p.buildQrCodeUrl().equals(sample);
  assert BluetoothAdapter.name.equals("Xiaomi Watch 6 eSIM");
  SystemProperties.map.put("persist.miwear.qr_redir","12345");
  assert p.buildQrCodeUrl().equals(sample.replace("34487","12345"));
  SystemProperties.map.put("persist.miwear.qr_redir","1&pid=2");
  assert p.buildQrCodeUrl().equals(sample);
  SystemProperties.map.remove("persist.miwear.qr_redir");
  SystemProperties.map.put("persist.sys.miwear.bt_name","A + B&");
  assert p.buildQrCodeUrl().contains("name=A+%2B+B%26&redir=");
  SystemProperties.map.remove("persist.sys.miwear.bt_name");
  SystemProperties.map.put("persist.miwear.qr_mode","legacy");
  assert p.buildQrCodeUrl().equals("https://hlth.io.mi.com/download?redir=7800&pid=22326"
          +"&name=Xiaomi%20Watch%206%207890&mac=AC1234567890");
  SystemProperties.map.remove("persist.miwear.qr_mode");
  assert BluetoothAdapter.mode==21;
  assert SystemProperties.map.get("mcu.ro.factory.mac_bt").equals("AC:12:34:56:78:90");
  assert android.provider.Settings.strings.get("mcu.ro.factory.mac_bt").equals("AC:12:34:56:78:90");
  assert !SystemProperties.map.getOrDefault("persist.device.psn","").isEmpty();
  Method frame=p.getClass().getDeclaredMethod("buildMiBeaconServiceData");
  frame.setAccessible(true);
  byte[] raw=(byte[])frame.invoke(p);
  assert ((raw[2]&255) | ((raw[3]&255)<<8))==22326;
  assert raw.length==19 && raw[1]==0x58;
  assert Arrays.equals(Arrays.copyOfRange(raw,5,11),new byte[]{(byte)0x90,0x78,0x56,0x34,0x12,(byte)0xAC});
  Field bound=p.getClass().getDeclaredField("mIsBonded");
  bound.setAccessible(true);
  bound.setBoolean(p,true);
  assert ((byte[])frame.invoke(p))[1]==0x59;
  bound.setBoolean(p,false);
  assert g.list.size()==1;
  cb.onServiceAdded(0,new BluetoothGattService(UUID.randomUUID(),0));
  assert g.list.size()==1;
  finish();
  BluetoothGattServer prev=g;
  BluetoothGattServerCallback old=cb;
  AdvertiseCallback oldAdv=BluetoothLeAdvertiser.cb;
  state(10);
  assert prev.closed && BluetoothLeAdvertiser.cb==null;
  state(12);
  assert g!=prev;
  old.onServiceAdded(0,prev.list.get(0));oldAdv.onStartFailure(9);
  assert g.list.size()==1 && !g.closed;
  cb.onServiceAdded(1,g.list.get(0));
  assert g.closed;tick();
  assert !g.closed;tick();assert g.closed;tick();finish();
  BluetoothDevice dev=new BluetoothDevice();
  cb.onConnectionStateChange(dev,0,2);
  BluetoothGattCharacteristic tx=(BluetoothGattCharacteristic)field("mProtoTxChar");
  Method send=p.getClass().getDeclaredMethod("sendBleNotification",BluetoothDevice.class,BluetoothGattCharacteristic.class,byte[].class);
  send.setAccessible(true);
  send.invoke(p,dev,tx,new byte[43]);assert g.sent.isEmpty();
  BluetoothGattDescriptor desc=new BluetoothGattDescriptor(UUID.randomUUID(),0);
  desc.ch=tx;cb.onDescriptorWriteRequest(dev,1,desc,false,true,0,new byte[]{1,0});
  send.invoke(p,dev,tx,new byte[43]);assert g.sent.equals(List.of(20));
  cb.onNotificationSent(dev,0);cb.onNotificationSent(dev,0);cb.onNotificationSent(dev,0);
  assert g.sent.equals(List.of(20,20,3)) && h.waiting.isEmpty();
  cb.onConnectionStateChange(dev,0,0);
  cb.onConnectionStateChange(dev,0,2);
  send.invoke(p,dev,tx,new byte[43]);assert g.sent.size()==3;
  state(10);BluetoothGattServer.reject=true;state(12);
  for(int i=0;i<4;i++){assert h.waiting.size()==1;tick();}
  assert h.waiting.isEmpty() && g.closed;
  BluetoothGattServer.reject=false;state(10);state(12);finish();
  state(10);
  BluetoothAdapter.on=false;
  BluetoothLeAdvertiser.cb=null;
  MiwearCPCBridge bridge=(MiwearCPCBridge)MiwearCPCBridge.getService();
  List<String> deliveries=new ArrayList<>();
  List<byte[]> qrPackets=new ArrayList<>();
  bridge.attachCallback(new com.xiaomi.miwear.service.IMiWearServiceCallback(){
   public IBinder asBinder(){return null;}
   public void onMessageReceived(String channel,byte[] bytes){deliveries.add(channel);if(channel.equals("/miwear/setupWizard"))qrPackets.add(bytes);}
  });
  assert deliveries.contains("/miwear/system/cpc");
  Handler bh=(Handler)read(bridge,"mHandler");
  bridge.sendMessage("/miwear/setupWizard",new byte[]{18,2,8,3});
  Object qr=read(read(bridge,"mPairingHandler"),"mQrFallback");
  assert bh.waiting.remove(qr);
  ((Runnable)qr).run();
  assert Collections.frequency(deliveries,"/miwear/setupWizard")==1;
  state(12);
  for(int i=0;i<3;i++) cb.onServiceAdded(0,g.list.get(i));
  BluetoothLeAdvertiser.cb.onStartSuccess(null);
  assert Collections.frequency(deliveries,"/miwear/setupWizard")==2;
  byte[] envelope=ProtoUtils.extractLengthDelimitedField(qrPackets.get(1),2);
  byte[] content=ProtoUtils.extractLengthDelimitedField(envelope,4);
  assert ProtoUtils.extractStringField(content,1).equals(sample);
  assert BluetoothAdapter.mode==23;
  Runnable expire=(Runnable)read(read(bridge,"mPairingHandler"),"mEndVisibility");
  assert bh.waiting.contains(expire);
  expire.run();
  assert BluetoothAdapter.mode==21;
  bridge.onDeviceBonded("test");
  assert !android.provider.Settings.values.containsKey("provision");
  bridge.sendMessage("/miwear/setupWizard",new byte[]{18,2,8,4});
  assert android.provider.Settings.values.get("provision")==1;
  assert !android.provider.Settings.values.containsKey("setup_skipped");
  System.out.println("RADIO PASS");
 }
}
