/* Copyright (C) 2002-2005 RealVNC Ltd.  All Rights Reserved.
 * Copyeight (C) 2011 D. R. Commander.  All Rights Reserved.
 * 
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * 
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */
#ifndef __RFB_ENCODINGS_H__
#define __RFB_ENCODINGS_H__

namespace rfb {

  const int encodingRaw = 0;
  const int encodingCopyRect = 1;
  const int encodingRRE = 2;
  const int encodingCoRRE = 4;
  const int encodingHextile = 5;
  const int encodingTight = 7;
  const int encodingZRLE = 16;
  const int encodingJPEG = 21;
  const int encodingH264 = 50;

  // LionRemote-specific, see VideoProtocol.h
  const int encodingLionVideo = 200;

  const int encodingMax = 255;

  const int pseudoEncodingXCursor = -240;
  const int pseudoEncodingCursor = -239;
  const int pseudoEncodingExtendedMouseButtons = -316;
  const int pseudoEncodingDesktopSize = -223;
  const int pseudoEncodingLEDState = -261;
  const int pseudoEncodingExtendedDesktopSize = -308;
  const int pseudoEncodingDesktopName = -307;
  const int pseudoEncodingFence = -312;
  const int pseudoEncodingContinuousUpdates = -313;
  const int pseudoEncodingCursorWithAlpha = -314;
  const int pseudoEncodingQEMUKeyEvent = -258;
  const int pseudoEncodingQEMUAudio = -259;

  // TightVNC-specific
  const int pseudoEncodingLastRect = -224;
  const int pseudoEncodingQualityLevel0 = -32;
  const int pseudoEncodingQualityLevel9 = -23;
  const int pseudoEncodingCompressLevel0 = -256;
  const int pseudoEncodingCompressLevel9 = -247;

  // TurboVNC-specific
  const int pseudoEncodingFineQualityLevel0 = -512;
  const int pseudoEncodingFineQualityLevel100 = -412;
  const int pseudoEncodingSubsamp1X = -768;
  const int pseudoEncodingSubsamp4X = -767;
  const int pseudoEncodingSubsamp2X = -766;
  const int pseudoEncodingSubsampGray = -765;
  const int pseudoEncodingSubsamp8X = -764;
  const int pseudoEncodingSubsamp16X = -763;

  // VMware-specific
  const int pseudoEncodingVMwareCursor = 0x574d5664;
  const int pseudoEncodingVMwareCursorPosition = 0x574d5666;
  const int pseudoEncodingVMwareLEDState = 0x574d5668;

  // UltraVNC-specific
  const int pseudoEncodingExtendedClipboard = 0xC0A1E5CE;

  // LionRemote-specific. The client sends one for each codec it can
  // decode: pseudoEncodingLionCodec0 + VideoCodec
  const int pseudoEncodingLionCodec0 = 0x4C494F00;

  // The server may send video over UDP, see VideoUdp.h. In a rect this has
  // a VideoUdpOffer.
  const int pseudoEncodingLionUdp = 0x4C494F10;
  // Keeps the order between UDP and the RFB connection. Has two u32: how many
  // updates with pixels came before this on the RFB connection, and the last
  // video frame that is older than the next one of those updates.
  const int pseudoEncodingLionOrder = 0x4C494F11;

  // The client can transfer files, see FileTransfer.h
  const int pseudoEncodingLionFiles = 0x4C494F12;

  // The client can forward devices, see DeviceChannel.h. In a rect this has the
  // token, the key for what the server sends, and the one for the client.
  const int pseudoEncodingLionDevices = 0x4C494F13;

  // The client also takes sound over UDP, where the server has that. Only the
  // samples go there, in the format of the QEMU audio messages.
  const int pseudoEncodingLionSound = 0x4C494F14;

  // More addresses of the server for UDP, with an u8 for how many, and then an
  // u32 for the IPv4 address and an u16 for the port of each. Sent right before
  // pseudoEncodingLionUdp.
  const int pseudoEncodingLionPaths = 0x4C494F15;

  // The client decodes natural LCEVC frames with separately coded Y, U and V
  // plane streams, so the server can encode them in parallel.
  const int pseudoEncodingLionLcevcPlanes = 0x4C494F16;

  // How many pictures a second the client can show, 1 to 1000, which is
  // added to this. A client that says nothing gets no more than 60.
  const int pseudoEncodingLionRate0 = 0x4C495000;

  int encodingNum(const char* name);
  const char* encodingName(int num);
}
#endif
