package com.example.testkey;

import android.os.Bundle;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.util.Log;


//import android.os.ILedService;
//import android.os.ServiceManager;
//import android.os//.SystemProperties;

import com.example.extern_led8_display_for_sc200_gc111.R;

import static java.lang.Thread.sleep;

@SuppressLint("NewApi")
public class MainActivity extends Activity {


	 final static String TAG="TestKey";
    private static final String TAG_QR = "MainActivity";


    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);
        Log.d(TAG, "test_led8__version_4");

    }

    @Override
    protected void onResume() {
        super.onResume();

    }

    @Override
    protected void onPause() {

        super.onPause();
    }


}
