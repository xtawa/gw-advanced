import com.miwear.server.*;
import android.os.*;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.content.*;
import static android.bluetooth.BluetoothManager.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.KeyPair;
import java.util.*;
import java.lang.reflect.*;
class RadioTest {
 static Handler h=new Handler(null);
 static PairingBeaconHandler p=new PairingBeaconHandler(null,h);
 static Object field(String name)throws Exception{Field f=p.getClass().getDeclaredField(name);f.setAccessible(true);return f.get(p);}
 static Object read(Object obj,String name)throws Exception{
  Field f=obj.getClass().getDeclaredField(name);
  f.setAccessible(true);
  return f.get(obj);
 }
 static void state(int value){BluetoothAdapter.on=value==12;Intent i=new Intent();i.action=BluetoothAdapter.ACTION_STATE_CHANGED;i.state=value;Context.receiver.onReceive(new Context(),i);}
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
 static byte[] buildSppVelaFrame(int type,int seq,byte[] body){
  int crc=MiFitnessCrypto.computeCrc16(body);
  byte[] pkt=new byte[8+body.length];
  pkt[0]=(byte)0xA5;pkt[1]=(byte)0xA5;pkt[2]=(byte)type;pkt[3]=(byte)seq;
  pkt[4]=(byte)(body.length&0xFF);pkt[5]=(byte)((body.length>>>8)&0xFF);
  pkt[6]=(byte)(crc&0xFF);pkt[7]=(byte)((crc>>>8)&0xFF);
  System.arraycopy(body,0,pkt,8,body.length);
  return pkt;
 }
 static byte[] buildVelaDataFrame(int seq,int op,byte[] wearPacket){
  byte[] body=new byte[2+wearPacket.length];
  body[0]=1;body[1]=(byte)op;
  System.arraycopy(wearPacket,0,body,2,wearPacket.length);
  return buildSppVelaFrame(3,seq,body);
 }
 static byte[] buildWearAcct(int id,byte[] acctBody){
  ByteArrayOutputStream wp=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(wp,1,1);
  ProtoUtils.writeVarintField(wp,2,id);
  if(acctBody!=null) ProtoUtils.writeBytesField(wp,3,acctBody);
  return wp.toByteArray();
 }
 static List<byte[]> splitA5Frames(byte[] raw){
  List<byte[]> out=new ArrayList<>();
  int pos=0;
  while(pos+8<=raw.length){
   assert (raw[pos]&0xFF)==0xA5 && (raw[pos+1]&0xFF)==0xA5;
   int len=(raw[pos+4]&0xFF)|((raw[pos+5]&0xFF)<<8);
   out.add(Arrays.copyOfRange(raw,pos,pos+8+len));
   pos+=8+len;
  }
  assert pos==raw.length;
  return out;
 }
 static byte[] buildConfirmPacket(boolean confirm){
  ByteArrayOutputStream c=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(c,1,confirm?1:0);
  ByteArrayOutputStream bp=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(bp,1,2);
  ProtoUtils.writeBytesField(bp,3,c.toByteArray());
  ByteArrayOutputStream sw=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(sw,1,1);
  ProtoUtils.writeBytesField(sw,2,bp.toByteArray());
  ByteArrayOutputStream env=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(env,1,1);
  ProtoUtils.writeBytesField(env,2,sw.toByteArray());
  return env.toByteArray();
 }
 static void testSppVelaBindAndAuth(PairingBeaconHandler ph)throws Exception{
  ByteArrayOutputStream out=new ByteArrayOutputStream();
  Field outField=ph.getClass().getDeclaredField("mSppClientOut");
  outField.setAccessible(true);
  outField.set(ph,out);
  Method parse=ph.getClass().getDeclaredMethod("parseSppFrames",OutputStream.class,BluetoothDevice.class,byte[].class,int.class);
  parse.setAccessible(true);

  // 1. SessionConfig (type=2, body={0x01}) -> L1_START_RSP (type=2)
  byte[] startReq=buildSppVelaFrame(2,0,new byte[]{0x01});
  parse.invoke(ph,out,null,startReq,startReq.length);
  List<byte[]> f1=splitA5Frames(out.toByteArray());
  assert f1.size()==1 && (f1.get(0)[2]&0xFF)==2;
  out.reset();

  // 2. GET_BIND_INFO (id=17) -> L1 ACK + vela-v5 Data [ch=1,op=1] BindInfoV2(model=miwear.watch.q61lte)
  byte[] f17=buildVelaDataFrame(0,1,buildWearAcct(17,new byte[0]));
  parse.invoke(ph,out,null,f17,f17.length);
  List<byte[]> r17=splitA5Frames(out.toByteArray());
  assert r17.size()==2 && (r17.get(0)[2]&0xFF)==1 && (r17.get(1)[2]&0xFF)==3;
  // Mi Fitness 3.62.0 rejects DATA 1 here with NAK(expected=0), then code 1005.
  assert r17.get(0)[3]==0 && r17.get(1)[3]==0 : "first BindInfo DATA must be seq 0";
  out.reset();
  byte[] ack=buildSppVelaFrame(1,0,new byte[0]);
  parse.invoke(ph,out,null,ack,ack.length);
  assert out.size()==0;
  // Empty NAK control frames must never trigger a bogus ACK.
  byte[] nak=buildSppVelaFrame(4,0,new byte[0]);
  parse.invoke(ph,out,null,nak,nak.length);
  assert out.size()==0 : "empty NAK frame must not be ACKed";
  // A fresh START on the same stream resets both peers' DATA sequence.
  parse.invoke(ph,out,null,startReq,startReq.length);
  out.reset();
  parse.invoke(ph,out,null,f17,f17.length);
  r17=splitA5Frames(out.toByteArray());
  assert r17.size()==2 && r17.get(1)[3]==0 : "START must reset DATA sequence";
  byte[] body17=Arrays.copyOfRange(r17.get(1),8,r17.get(1).length);
  assert body17[0]==1 && body17[1]==1;
  byte[] wp17=Arrays.copyOfRange(body17,2,body17.length);
  assert ProtoUtils.extractVarintField(wp17,1,-1)==1 && ProtoUtils.extractVarintField(wp17,2,-1)==17;
  byte[] bi=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wp17,3),12);
  assert "miwear.watch.q61lte".equals(ProtoUtils.extractStringField(bi,4));
  out.reset();

  // 3. APP_VERIFY (id=18, Account field 17 -> field 2 = phonePub64)
  KeyPair phoneKp=MiFitnessCrypto.generateEcdhP256KeyPair();
  byte[] phonePub64=MiFitnessCrypto.ecdhPubRaw64(phoneKp);
  ByteArrayOutputStream av=new ByteArrayOutputStream();
  ProtoUtils.writeStringField(av,1,"phone-dev-1");
  ProtoUtils.writeBytesField(av,2,phonePub64);
  ByteArrayOutputStream acct18=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(acct18,17,av.toByteArray());
  byte[] f18=buildVelaDataFrame(1,1,buildWearAcct(18,acct18.toByteArray()));
  parse.invoke(ph,out,null,f18,f18.length);
  List<byte[]> r18=splitA5Frames(out.toByteArray());
  assert r18.size()==2 && (r18.get(1)[2]&0xFF)==3;
  assert r18.get(0)[3]==1 && r18.get(1)[3]==1 : "second DATA must be seq 1";
  byte[] wp18=Arrays.copyOfRange(r18.get(1),10,r18.get(1).length);
  byte[] dv18=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wp18,3),18);
  byte[] watchPub64=ProtoUtils.extractLengthDelimitedField(dv18,1);
  byte[] watchRand16=ProtoUtils.extractLengthDelimitedField(dv18,2);
  byte[] watchSig=ProtoUtils.extractLengthDelimitedField(dv18,3);
  assert watchPub64.length==64 && watchRand16.length==16;
  byte[] shared=MiFitnessCrypto.ecdhSharedSecret(phoneKp,watchPub64);
  assert Arrays.equals(watchSig,MiFitnessCrypto.hmacSha256(shared,watchRand16));
  out.reset();

  // 4. CONFIRM (id=19, Account field 19 -> appRandom16 + HMAC(shared, appRandom16))
  byte[] appRand16=new byte[16];
  Arrays.fill(appRand16,(byte)0x5A);
  ByteArrayOutputStream cf=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(cf,1,appRand16);
  ProtoUtils.writeBytesField(cf,2,MiFitnessCrypto.hmacSha256(shared,appRand16));
  ByteArrayOutputStream acct19=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(acct19,19,cf.toByteArray());
  byte[] f19=buildVelaDataFrame(2,1,buildWearAcct(19,acct19.toByteArray()));
  parse.invoke(ph,out,null,f19,f19.length);
  List<byte[]> r19=splitA5Frames(out.toByteArray());
  assert r19.size()==2;
  byte[] wp19=Arrays.copyOfRange(r19.get(1),10,r19.get(1).length);
  byte[] cr19=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wp19,3),20);
  assert ProtoUtils.extractVarintField(cr19,1,-1)==1;
  out.reset();

  // 5. BIND_RESULT (id=25, Account field 29 -> inner field 1 = Mi-CCM(bindKey=okm[16:32], nonce=0x10..0x1b, "bind-data"))
  byte[] salt=new byte[32];
  System.arraycopy(appRand16,0,salt,0,16);
  System.arraycopy(watchRand16,0,salt,16,16);
  byte[] bindOkm=MiFitnessCrypto.hkdfSha256(shared,salt,"miwear-bind".getBytes(StandardCharsets.UTF_8),64);
  byte[] bindKey16=Arrays.copyOfRange(bindOkm,16,32);
  byte[] appToken16=Arrays.copyOfRange(bindOkm,40,56);
  ByteArrayOutputStream uidPb=new ByteArrayOutputStream();
  ProtoUtils.writeStringField(uidPb,1,"987654321");
  byte[] nonce12=new byte[]{0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1A,0x1B};
  byte[] encBlob=MiFitnessCrypto.miCcmEncrypt(bindKey16,nonce12,"bind-data".getBytes(StandardCharsets.UTF_8),uidPb.toByteArray());
  ByteArrayOutputStream bWrap=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(bWrap,1,encBlob);
  ByteArrayOutputStream acct25=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(acct25,29,bWrap.toByteArray());
  byte[] f25=buildVelaDataFrame(3,1,buildWearAcct(25,acct25.toByteArray()));
  parse.invoke(ph,out,null,f25,f25.length);
  List<byte[]> r25=splitA5Frames(out.toByteArray());
  assert r25.size()==2 && ph.isBonded();
  byte[] wp25=Arrays.copyOfRange(r25.get(1),10,r25.get(1).length);
  assert ProtoUtils.extractVarintField(ProtoUtils.extractLengthDelimitedField(wp25,3),3,-1)==0;
  assert "987654321".equals(SystemProperties.map.get("persist.miwear_companion_user_id"));
  out.reset();

  // 6. Re-Auth APP_VERIFY (id=26) + APP_CONFIRM (id=27) -> AES-128-CTR encrypted session
  byte[] authAppRand=new byte[16];
  Arrays.fill(authAppRand,(byte)0x3C);
  ByteArrayOutputStream a26=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(a26,1,authAppRand);
  ByteArrayOutputStream acct26=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(acct26,30,a26.toByteArray());
  byte[] f26=buildVelaDataFrame(4,1,buildWearAcct(26,acct26.toByteArray()));
  parse.invoke(ph,out,null,f26,f26.length);
  List<byte[]> r26=splitA5Frames(out.toByteArray());
  assert r26.size()==2;
  byte[] wp26=Arrays.copyOfRange(r26.get(1),10,r26.get(1).length);
  byte[] dv26=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wp26,3),31);
  byte[] authDevRand=ProtoUtils.extractLengthDelimitedField(dv26,1);
  byte[] authDevSig=ProtoUtils.extractLengthDelimitedField(dv26,2);
  byte[] authSalt=new byte[32];
  System.arraycopy(authAppRand,0,authSalt,0,16);
  System.arraycopy(authDevRand,0,authSalt,16,16);
  byte[] authOkm=MiFitnessCrypto.hkdfSha256(appToken16,authSalt,"miwear-auth".getBytes(StandardCharsets.UTF_8),48);
  byte[] devKey16=Arrays.copyOfRange(authOkm,0,16);
  byte[] appKey16=Arrays.copyOfRange(authOkm,16,32);
  assert Arrays.equals(authDevSig,MiFitnessCrypto.hmacSha256(devKey16,authDevRand,authAppRand));
  out.reset();

  ByteArrayOutputStream a27=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(a27,1,MiFitnessCrypto.hmacSha256(appKey16,authAppRand,authDevRand));
  ByteArrayOutputStream acct27=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(acct27,32,a27.toByteArray());
  byte[] f27=buildVelaDataFrame(5,1,buildWearAcct(27,acct27.toByteArray()));
  parse.invoke(ph,out,null,f27,f27.length);
  List<byte[]> r27=splitA5Frames(out.toByteArray());
  assert r27.size()==2;
  byte[] wp27=Arrays.copyOfRange(r27.get(1),10,r27.get(1).length);
  byte[] dc27=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wp27,3),33);
  assert ProtoUtils.extractVarintField(dc27,2,-1)==0x227;
  out.reset();

  // 7. Encrypted System DeviceStatus (type=2, id=1) returns live BatteryManager telemetry (72%, charging=1)
  ByteArrayOutputStream sysReq=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(sysReq,1,2);
  ProtoUtils.writeVarintField(sysReq,2,1);
  byte[] encSysReq=MiFitnessCrypto.aesCtrWithKeyIv(appKey16,sysReq.toByteArray());
  byte[] fSys=buildVelaDataFrame(6,2,encSysReq);
  parse.invoke(ph,out,null,fSys,fSys.length);
  List<byte[]> rSys=splitA5Frames(out.toByteArray());
  assert rSys.size()==2 && (rSys.get(1)[8]&0xFF)==1 && (rSys.get(1)[9]&0xFF)==2;
  byte[] decSysRsp=MiFitnessCrypto.aesCtrWithKeyIv(devKey16,Arrays.copyOfRange(rSys.get(1),10,rSys.get(1).length));
  assert ProtoUtils.extractVarintField(decSysRsp,1,-1)==2 && ProtoUtils.extractVarintField(decSysRsp,2,-1)==1;
  byte[] battInfo=ProtoUtils.extractLengthDelimitedField(
      ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(decSysRsp,4),2),1);
  assert ProtoUtils.extractVarintField(battInfo,1,-1)==72 : "expected live battery 72%";
  assert ProtoUtils.extractVarintField(battInfo,3,-1)==1 : "expected charging=1";
  out.reset();

  // 8. Encrypted SET_SYSTEM_TIME (type=2, id=3) applies timezone, wall clock, and 24h format via AlarmManager
  ByteArrayOutputStream dt=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(dt,1,2027);
  ProtoUtils.writeVarintField(dt,2,1);
  ProtoUtils.writeVarintField(dt,3,3);
  ByteArrayOutputStream tm=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(tm,1,8);
  ProtoUtils.writeVarintField(tm,2,30);
  ProtoUtils.writeVarintField(tm,3,15);
  ByteArrayOutputStream tz=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(tz,1,64); // zigzag(+32) = +8h
  ProtoUtils.writeStringField(tz,3,"Asia/Shanghai");
  ByteArrayOutputStream stMsg=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(stMsg,1,dt.toByteArray());
  ProtoUtils.writeBytesField(stMsg,2,tm.toByteArray());
  ProtoUtils.writeBytesField(stMsg,3,tz.toByteArray());
  ProtoUtils.writeVarintField(stMsg,4,0); // 24h
  ByteArrayOutputStream sys3Body=new ByteArrayOutputStream();
  ProtoUtils.writeBytesField(sys3Body,4,stMsg.toByteArray());
  ByteArrayOutputStream sys3Req=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(sys3Req,1,2);
  ProtoUtils.writeVarintField(sys3Req,2,3);
  ProtoUtils.writeBytesField(sys3Req,4,sys3Body.toByteArray());
  byte[] fSys3=buildVelaDataFrame(7,2,MiFitnessCrypto.aesCtrWithKeyIv(appKey16,sys3Req.toByteArray()));
  parse.invoke(ph,out,null,fSys3,fSys3.length);
  List<byte[]> rSys3=splitA5Frames(out.toByteArray());
  assert rSys3.size()==2 && (rSys3.get(1)[9]&0xFF)==2;
  assert "Asia/Shanghai".equals(android.app.AlarmManager.lastTz) : "SET_SYSTEM_TIME must set timezone";
  assert android.app.AlarmManager.lastTime > 1700000000000L : "SET_SYSTEM_TIME must set epoch ms";
  assert "24".equals(android.provider.Settings.strings.get("time_12_24"));
  out.reset();

  // 9. Post-auth COMPANION_CAPABILITY (type=1, id=31) must reply encrypted when mSessionEncrypted=true
  byte[] f31=buildVelaDataFrame(8,2,MiFitnessCrypto.aesCtrWithKeyIv(appKey16,buildWearAcct(31,new byte[0])));
  parse.invoke(ph,out,null,f31,f31.length);
  List<byte[]> r31=splitA5Frames(out.toByteArray());
  assert r31.size()==2 && (r31.get(1)[9]&0xFF)==2 : "id=31 must reply encrypted post-auth";
  byte[] dec31=MiFitnessCrypto.aesCtrWithKeyIv(devKey16,Arrays.copyOfRange(r31.get(1),10,r31.get(1).length));
  assert ProtoUtils.extractVarintField(dec31,1,-1)==1 && ProtoUtils.extractVarintField(dec31,2,-1)==31;
  out.reset();

  // Exercise the full 8-bit sequence space independently of account state.
  Method send=ph.getClass().getDeclaredMethod("sendWearPacketOverSpp",byte[].class,boolean.class);
  send.setAccessible(true);
  parse.invoke(ph,out,null,startReq,startReq.length);
  for(int i=0;i<=256;i++){
   out.reset();
   send.invoke(ph,new byte[]{1},false);
   List<byte[]> frames=splitA5Frames(out.toByteArray());
   assert frames.size()==1 && (frames.get(0)[3]&255)==(i&255);
  }
  outField.set(ph,null);
 }
 public static void main(String[]args)throws Exception{
  BluetoothAdapter.on=false;
  p.ensureInitialized();
  assert g==null;
  state(12);
  String expectedQr="https://hlth.io.mi.com/download?redir=34487&name=Xiaomi%20Watch%206%20eSIM&mac=AC1234567890";
  assert p.buildQrCodeUrl().equals(expectedQr);
  assert BluetoothAdapter.name.equals("Xiaomi Watch 6 eSIM");
  SystemProperties.map.put("persist.miwear.qr_mode","v3");
  assert p.buildQrCodeUrl().equals("https://watch.iot.mi.com/download-apps-v3.html?mac=AC1234567890&name=Xiaomi+Watch+6+eSIM&redir=34487&region=cn");
  SystemProperties.map.put("persist.miwear.qr_mode","legacy");
  assert p.buildQrCodeUrl().equals("https://hlth.io.mi.com/download?redir=7800&pid=34487&name=Xiaomi%20Watch%206%207890&mac=AC1234567890");
  SystemProperties.map.remove("persist.miwear.qr_mode");
  android.provider.Settings.strings.put("mcu.persist.system.pid","22326");
  assert McuSettingsStore.getWatchPid()==22326;
  android.provider.Settings.strings.remove("mcu.persist.system.pid");
  assert McuSettingsStore.getWatchPid()==34487;
  SystemProperties.map.put("persist.sys.miwear.psn","55100/CUSTOMPSN99");
  assert "55100/CUSTOMPSN99".equals(McuSettingsStore.getWatchPsn());
  SystemProperties.map.remove("persist.sys.miwear.psn");
  assert BluetoothAdapter.mode==21;
  assert SystemProperties.map.get("mcu.ro.factory.mac_bt").equals("AC:12:34:56:78:90");
  assert android.provider.Settings.strings.get("mcu.ro.factory.mac_bt").equals("AC:12:34:56:78:90");
  assert !SystemProperties.map.getOrDefault("persist.device.psn","").isEmpty();
  Method frame=p.getClass().getDeclaredMethod("buildMiBeaconServiceData");
  frame.setAccessible(true);
  byte[] raw=(byte[])frame.invoke(p);
  assert raw.length==19 && raw[1]==0x58;
  assert ((raw[2]&0xFF)|((raw[3]&0xFF)<<8))==34487;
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
  desc.ch=tx;cb.onDescriptorWriteRequest(dev,1,desc,false,true,0,new byte[]{2,0});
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
  List<byte[]> wizardPackets=new ArrayList<>();
  Map<String,byte[]> lastByChannel=new HashMap<>();
  bridge.attachCallback(new com.xiaomi.miwear.service.IMiWearServiceCallback(){
   public IBinder asBinder(){return null;}
   public void onMessageReceived(String channel,byte[] bytes){deliveries.add(channel);lastByChannel.put(channel,bytes);if("/miwear/setupWizard".equals(channel))wizardPackets.add(bytes);}
  });
  assert deliveries.contains("/miwear/system/cpc");
  Handler bh=(Handler)read(bridge,"mHandler");
  PairingBeaconHandler bph=(PairingBeaconHandler)read(bridge,"mPairingHandler");
  HealthSensorBridge hsb=(HealthSensorBridge)read(bridge,"mHealthBridge");
  bridge.sendMessage("/miwear/setupWizard",new byte[]{18,2,8,3});
  Object qr=read(bph,"mQrFallback");
  assert bh.waiting.remove(qr);
  ((Runnable)qr).run();
  assert Collections.frequency(deliveries,"/miwear/setupWizard")==1;
  state(12);
  for(int i=0;i<3;i++) cb.onServiceAdded(0,g.list.get(i));
  BluetoothLeAdvertiser.cb.onStartSuccess(null);
  assert Collections.frequency(deliveries,"/miwear/setupWizard")==2;
  byte[] qrEnv=ProtoUtils.extractLengthDelimitedField(wizardPackets.get(1),2);
  assert ProtoUtils.extractStringField(ProtoUtils.extractLengthDelimitedField(qrEnv,4),1).equals(expectedQr);
  assert BluetoothAdapter.mode==23;

  // Test native SetupWizard BTPairInfo.DISPLAY -> CONFIRM(false/true) -> BOND_BONDED
  BluetoothDevice phone=new BluetoothDevice();
  phone.name="S24";phone.address="AA:BB:CC:DD:EE:FF";
  Intent pairReq=new Intent();
  pairReq.action=BluetoothDevice.ACTION_PAIRING_REQUEST;
  pairReq.peer=phone;pairReq.variant=2;pairReq.key=42;
  Context.receiver.onReceive(new Context(),pairReq);
  byte[] dispEnv=ProtoUtils.extractLengthDelimitedField(wizardPackets.get(wizardPackets.size()-1),2);
  byte[] dispBp=ProtoUtils.extractLengthDelimitedField(dispEnv,2);
  assert ProtoUtils.extractVarintField(dispBp,1,-1)==1;
  byte[] dispMsg=ProtoUtils.extractLengthDelimitedField(dispBp,2);
  assert ProtoUtils.extractVarintField(dispMsg,1,-1)==42;
  assert "S24 (000042)".equals(ProtoUtils.extractStringField(dispMsg,2));
  assert Arrays.equals(ProtoUtils.extractLengthDelimitedField(dispMsg,3),new byte[]{(byte)0xAA,(byte)0xBB,(byte)0xCC,(byte)0xDD,(byte)0xEE,(byte)0xFF});

  // User taps X (reject) -> rejectCount==1, cancelCount==1, BT_PAIR_RESULT(false)
  bridge.sendMessage("/miwear/setupWizard",buildConfirmPacket(false));
  assert phone.rejectCount==1 && phone.cancelCount==1;
  byte[] rejBp=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wizardPackets.get(wizardPackets.size()-1),2),2);
  assert ProtoUtils.extractVarintField(rejBp,1,-1)==3;
  assert ProtoUtils.extractVarintField(ProtoUtils.extractLengthDelimitedField(rejBp,4),1,-1)==0;

  // Retry pairing request -> user taps checkmark -> setPairingConfirmation(true) -> BOND_BONDED -> BT_PAIR_RESULT(true)
  Context.receiver.onReceive(new Context(),pairReq);
  bridge.sendMessage("/miwear/setupWizard",buildConfirmPacket(true));
  assert phone.confirmCount==1;
  Intent bonded=new Intent();
  bonded.action=BluetoothDevice.ACTION_BOND_STATE_CHANGED;
  bonded.peer=phone;bonded.prevState=11;bonded.state=12;
  Context.receiver.onReceive(new Context(),bonded);
  byte[] okBp=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(wizardPackets.get(wizardPackets.size()-1),2),2);
  assert ProtoUtils.extractVarintField(okBp,1,-1)==3;
  assert ProtoUtils.extractVarintField(ProtoUtils.extractLengthDelimitedField(okBp,4),1,-1)==1;

  Runnable expire=(Runnable)read(bph,"mEndVisibility");
  assert bh.waiting.contains(expire);
  expire.run();
  assert BluetoothAdapter.mode==21;

  // Test HealthSensorBridge: passive batched sensors active, HR strictly idle (0 mW) until requested
  assert Context.sensorManager.active.containsKey(android.hardware.Sensor.TYPE_STEP_COUNTER);
  assert Context.sensorManager.active.containsKey(android.hardware.Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT);
  assert !hsb.isHeartRateActive() && !Context.sensorManager.active.containsKey(android.hardware.Sensor.TYPE_HEART_RATE);

  // On-demand HR starts on-body, records BPM, and auto-stops immediately on off-body
  assert hsb.startOnDemandHeartRate(30000L) && hsb.isHeartRateActive();
  android.hardware.SensorEvent hrEv=new android.hardware.SensorEvent();
  hrEv.sensor=new android.hardware.Sensor(android.hardware.Sensor.TYPE_HEART_RATE);
  hrEv.values=new float[]{78.4f};
  Context.sensorManager.active.get(android.hardware.Sensor.TYPE_HEART_RATE).onSensorChanged(hrEv);
  assert hsb.getLatestHeartRateBpm()==78;
  android.hardware.SensorEvent offEv=new android.hardware.SensorEvent();
  offEv.sensor=new android.hardware.Sensor(android.hardware.Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT);
  offEv.values=new float[]{0.0f};
  Context.sensorManager.active.get(android.hardware.Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT).onSensorChanged(offEv);
  assert !hsb.isOnBody() && !hsb.isHeartRateActive() : "HR must stop immediately on off-body";
  assert !hsb.startOnDemandHeartRate(30000L) : "HR must not start while off-body";
  offEv.values=new float[]{1.0f};
  Context.sensorManager.active.get(android.hardware.Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT).onSensorChanged(offEv);
  assert hsb.isOnBody();

  // Barometer CPC calibration persistence + one-shot LPS28DFW pressure reply
  ByteArrayOutputStream baroReq=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(baroReq,7,1); // MANUAL
  ProtoUtils.writeVarintField(baroReq,8,350); // manualAlti=350m
  ByteArrayOutputStream smReq=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(smReq,1,1);
  ProtoUtils.writeBytesField(smReq,2,baroReq.toByteArray());
  ByteArrayOutputStream baroPkt=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(baroPkt,1,9);
  ProtoUtils.writeBytesField(baroPkt,10,smReq.toByteArray());
  bridge.sendMessage("/miwear/smallapps/barometer",baroPkt.toByteArray());
  android.hardware.SensorEvent pEv=new android.hardware.SensorEvent();
  pEv.sensor=new android.hardware.Sensor(android.hardware.Sensor.TYPE_PRESSURE);
  pEv.values=new float[]{1005.2f};
  Context.sensorManager.active.get(android.hardware.Sensor.TYPE_PRESSURE).onSensorChanged(pEv);
  assert !Context.sensorManager.active.containsKey(android.hardware.Sensor.TYPE_PRESSURE) : "one-shot pressure must unregister";
  byte[] baroRsp=lastByChannel.get("/miwear/smallapps/barometer");
  assert ProtoUtils.extractVarintField(baroRsp,1,-1)==9;
  byte[] baroOut=ProtoUtils.extractLengthDelimitedField(ProtoUtils.extractLengthDelimitedField(baroRsp,10),2);
  assert ProtoUtils.extractVarintField(baroOut,4,-1)==1005;
  assert ProtoUtils.extractVarintField(baroOut,7,-1)==1 && ProtoUtils.extractVarintField(baroOut,8,-1)==350;

  // FitnessCpcProto HR config sync (CONFIG_HR_SYNC_TO_MCU=6 -> CONFIG_HR_SYNC_TO_AP=5)
  ByteArrayOutputStream hrCfg=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(hrCfg,1,6);
  ProtoUtils.writeBytesField(hrCfg,4,new byte[]{8,1});
  ByteArrayOutputStream fitPkt=new ByteArrayOutputStream();
  ProtoUtils.writeVarintField(fitPkt,1,6);
  ProtoUtils.writeBytesField(fitPkt,7,hrCfg.toByteArray());
  bridge.sendMessage("/miwear/fitness/hr",fitPkt.toByteArray());
  byte[] hrRsp=lastByChannel.get("/miwear/fitness/hr");
  assert ProtoUtils.extractVarintField(hrRsp,1,-1)==6;
  assert ProtoUtils.extractVarintField(ProtoUtils.extractLengthDelimitedField(hrRsp,7),1,-1)==5;

  // MCU Settings ContentObserver sync: mcu.system.sleepmode=1 -> low_power=1 & PowerManager powerSave=true
  android.provider.Settings.strings.put("mcu.system.sleepmode","1");
  ContentResolver.observers.get("secure:mcu.system.sleepmode")
      .onChange(false,android.provider.Settings.Secure.getUriFor("mcu.system.sleepmode"));
  assert android.provider.Settings.values.get("low_power")==1 && Context.powerManager.powerSave;

  // Test full Vela-v5 SPP A5A5 bind (id=17..25) + re-auth (id=26..27) + encrypted system/time/id=31 packets
  testSppVelaBindAndAuth(bph);
  assert !android.provider.Settings.values.containsKey("provision");
  assert BluetoothAdapter.mode==21;
  bridge.onDeviceBonded("test");
  assert !android.provider.Settings.values.containsKey("provision");
  bridge.sendMessage("/miwear/setupWizard",new byte[]{18,2,8,4});
  assert android.provider.Settings.values.get("provision")==1;
  assert !android.provider.Settings.values.containsKey("setup_skipped");
  System.out.println("RADIO PASS");
 }
}
